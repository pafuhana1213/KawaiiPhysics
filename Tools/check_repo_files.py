import subprocess
import sys
from pathlib import Path


# レビューで気付きにくく、入ると利用者の環境で壊れるファイルを検査します。
REPO_ROOT = Path(__file__).resolve().parent.parent
LOCMETA_PATH = "Plugins/KawaiiPhysics/Content/Localization/KawaiiPhysics/KawaiiPhysics.locmeta"
LOCMETA_VERSION_OFFSET = 16
LOCMETA_VERSION = 1
UTF8_BOM = b"\xef\xbb\xbf"
BOM_CHECK_PATTERNS = ["*.h", "*.cpp", "*.inl", "*.cs", "*.po"]


def check_locmeta(data: bytes) -> list[str]:
    # UE 5.7以降のgatherは版2で書き出し、UE 5.6以前では読めず翻訳が表示されなくなります。
    # 先頭16バイトの識別子の次の1バイトが版です。サイズは言語の数で変わるので見ません。
    if len(data) <= LOCMETA_VERSION_OFFSET:
        return [f"{LOCMETA_PATH}: file is too short ({len(data)} bytes)"]
    version = data[LOCMETA_VERSION_OFFSET]
    if version != LOCMETA_VERSION:
        return [f"{LOCMETA_PATH}: expected format version {LOCMETA_VERSION}, found {version}"]
    return []


def check_double_bom(path: str, data: bytes) -> list[str]:
    # BOMが2つあると、2つ目が文字として解釈されてコンパイルやpoの読み込みが失敗します。
    if data.startswith(UTF8_BOM * 2):
        return [f"{path}: starts with more than one UTF-8 BOM"]
    return []


def list_tracked_files(patterns: list[str]) -> list[str]:
    output = subprocess.run(
        ["git", "ls-files", "-z", "--", *patterns],
        cwd=REPO_ROOT,
        check=True,
        capture_output=True,
    ).stdout
    return [path for path in output.decode("utf-8").split("\0") if path]


def main() -> int:
    failures: list[str] = []

    locmeta = REPO_ROOT / LOCMETA_PATH
    if locmeta.exists():
        failures.extend(check_locmeta(locmeta.read_bytes()))
    else:
        failures.append(f"{LOCMETA_PATH}: file not found")

    checked = 0
    for path in list_tracked_files(BOM_CHECK_PATTERNS):
        file = REPO_ROOT / path
        # 作業コピーで削除済みのファイルは対象外です。
        if not file.is_file():
            continue
        failures.extend(check_double_bom(path, file.read_bytes()))
        checked += 1
    if checked == 0:
        failures.append("no source files were found to check")

    if failures:
        for failure in failures:
            print(failure)
        return 1

    print(f"Repository file check passed: locmeta version {LOCMETA_VERSION}, {checked} text files.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
