# Kawaii Physics

![UE Version](https://img.shields.io/badge/Unreal%20Engine-5.3--5.9-0e1128?logo=unrealengine&logoColor=white)
[![Docs](https://img.shields.io/badge/Docs-Portal-blue)](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs)
[![GitHub release (latest by tag)](https://img.shields.io/github/v/release/pafuhana1213/KawaiiPhysics)](https://github.com/pafuhana1213/KawaiiPhysics/releases)
[![Downloads](https://img.shields.io/github/downloads/pafuhana1213/KawaiiPhysics/total)](https://github.com/pafuhana1213/KawaiiPhysics/releases)
[![Discussions](https://img.shields.io/github/discussions/pafuhana1213/KawaiiPhysics?logo=github)](https://github.com/pafuhana1213/KawaiiPhysics/discussions)
[![GitHub contributors](https://img.shields.io/github/contributors/pafuhana1213/KawaiiPhysics?logo=github)](https://github.com/pafuhana1213/KawaiiPhysics/graphs/contributors)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/pafuhana1213/KawaiiPhysics)
[![X (formerly Twitter) Follow](https://img.shields.io/twitter/follow/pafuhana1213?style=social)](https://twitter.com/pafuhana1213)

[English README](README.md)

---

Kawaii Physicsは、Unreal Engine向けのシンプルな疑似物理プラグインです。  
髪、スカート、胸などの揺れものを「かんたんに」「かわいく」揺らすことができます。

<a href="https://youtu.be/0f-l-SP07Mo">
  <img src="https://github.com/user-attachments/assets/0bc33f5c-c7db-49b3-8e98-75dc062a4e2a" alt="Demo Video" width="640px">
</a>

[デモ動画 (Demo Video)](https://youtu.be/0f-l-SP07Mo)

<details>
<summary>目次 (Contents)</summary>

- [ギャラリー](#ギャラリー)
- [特徴](#特徴)
- [導入方法](#導入方法)
- [ドキュメント＆コミュニティ](#ドキュメントコミュニティ)
- [解説記事・動画](#解説記事動画)
- [サンプル](#サンプル)
- [採用実績](#採用実績)
- [関連ツール](#関連ツール)
- [ライセンス](#ライセンス)
- [作者](#作者)
- [更新履歴](#更新履歴)

</details>

## ギャラリー

<img src="https://github.com/user-attachments/assets/fda69859-b60f-4fde-a683-62da3e2839e4" alt="compare" width="640px">

*キャラクター：Grayちゃん（rarihoma）*

<img src="https://github.com/user-attachments/assets/28d72d0c-4423-41c7-bc52-c5c7c3886e02" alt="dance5" width="640px">

*キャラクター：[オリジナル3Dモデル『ルゼブル』-Lzebul-](https://booth.pm/ja/items/4887691) / モーション：[ミライ小町](https://www.miraikomachi.com/download/)*

<img src="https://github.com/user-attachments/assets/63faed3c-8aaa-4d4d-ae33-e98f9c8c15fd" alt="danceKano" width="640px">

*キャラクター：[TA式 鷺宮カノ](https://uzurig.com/ja/uzurig2-rigging-plugin-for-maya-jp/) / モーション：[しかのこのこのここしたんたん](https://booth.pm/ja/items/5975857) / セットアップ：[株式会社TA様](https://xta.co.jp/)*

## 特徴

<table>
  <tr>
    <td><img src="https://github.com/pafuhana1213/Screenshot/blob/master/KawaiiPhysics2.jpg?raw=true" width="320"></td>
    <td><img src="https://github.com/pafuhana1213/Screenshot/blob/master/KawaiiPhysics4.gif?raw=true" width="320"></td>
  </tr>
</table>

### 基本・パフォーマンス

- AnimGraphに`KawaiiPhysics`ノードをひとつ追加するだけで、アニメーションやキャラクターの動きに合わせて揺れものを制御できます
- PhysXに頼らない軽量な計算で動作し、ボーンの長さを保つため計算が破綻しても伸び縮みしません
- 曲げ角度を円錐や親ボーンのローカル軸ごと（`Per Axis`）に制限でき、ヒンジや片側のみの曲げも表現できます

### コリジョン・貫通対策

- 球・カプセル・テーパードカプセル・箱・平面のコリジョンに対応し、ビューポート上で直感的に調整できます
- `BoneConstraint`や`SyncBone`により、スカートなどの突き抜けを抑えられます
- `Simple World Collision`により、ボーンごとのトレースなしで周囲のレベル形状と衝突させられます

### 外力・風・ランタイム制御

- 風や重力に加え、演出用のカスタム外力や時間変化する自然な風（`Procedural Wind`）を適用できます
- Blueprint・C++・AnimNotify・Sequencerから、パラメータや外力、設定倍率、ノード単位の速度（`TimeScale`）を実行時に制御できます

### 再利用・ワークフロー

- `DataAsset`や`PhysicsAsset`、タグ指定のプリセットで設定を使い回せます
- コリジョンや風を複数のノード・コンポーネント間で共有できます（`Shared Publisher`、Experimental）

各機能の詳細や最新機能は[公式ドキュメント](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs)および[更新履歴](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/changelog)をご覧ください。

### 参考資料

物理挙動を実装するにあたって、以下の資料を参考にしました。

- [次期アイドルマスター グラフィクス＆アニメーション プログラミング プレビュー](https://cedil.cesa.or.jp/cedil_sessions/view/416)

## 導入方法

### 1. ダウンロード

C++ビルド環境がない場合は、以下のいずれかからビルド済みのプラグインをダウンロードしてください。

- **[GitHub Releases](https://github.com/pafuhana1213/KawaiiPhysics/releases/)**
- **[FAB](https://www.fab.com/ja/listings/f870c07e-0a02-4a78-a888-e52a22794572)**（内容はGitHub版と同じです）
- **[Booth](https://pafuhana1213.booth.pm/items/5943534)**（ストアをフォローすると更新通知が届きます）

### 2. 対応バージョン

- **UE 5.3 ~ 5.9**
- UE 4.27：[v1.11.1](https://github.com/pafuhana1213/KawaiiPhysics/releases/tag/20230830-v1.11.1)

### 3. インストール・使い方

ダウンロードした`KawaiiPhysics`フォルダをプロジェクトの`Plugins`フォルダへコピーし、Animation BlueprintのAnimGraphに`KawaiiPhysics`ノードを追加して利用します。

- [インストール手順](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/getting-started/installation)
- [クイックスタート](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/getting-started/quick-start)
- [パラメータ解説](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/parameters/physics)

> [!NOTE]
> Blueprintのみのプロジェクトでパッケージ化するとエラーが出る場合があります。その際はC++プロジェクトに変換するか、[こちらの記事](https://papersloth.hatenablog.com/entry/2024/02/14/201629)を参考にしてください。

## ドキュメント＆コミュニティ

- **[Portal](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs)**：公式ドキュメント（最新）
- **[Wiki](https://github.com/pafuhana1213/KawaiiPhysics/wiki)**：旧ドキュメント（最新情報はポータルへ移行しました）
- **[DeepWiki](https://deepwiki.com/pafuhana1213/KawaiiPhysics)**：AIによる自動生成ドキュメント
- **[Discussions](https://github.com/pafuhana1213/KawaiiPhysics/discussions)**：質問・要望・雑談など
- **[Issues](https://github.com/pafuhana1213/KawaiiPhysics/issues)**：不具合報告

## 解説記事・動画

### 公式

- [揺れ骨用自作AnimNode「Kawaii Physics」の内部実装解説的なもの その1](http://pafuhana1213.hatenablog.com/entry/2019/07/26/171046)
- [#ControlRig を使ったスカートの突き抜け対策と#KawaiiPhysics を併用してみるテスト](https://twitter.com/pafuhana1213/status/1300454762542817280)

### 非公式（ありがとうございます！）

- [揺れモノ超ド素人がKawaiiPhysicsを使って、感覚を頼りに女性キャラクターモデルのKawaiiを増す方法まとめ](https://qiita.com/YuukiOgino/items/7f3198a90dab43019f26)
- [揺れものとコントロールリグ UEを使用したバーチャルライブでの実例](https://www.docswell.com/s/indieusgames/K4Q2XJ-2024-06-14-175045)
- [【UE】揺れ物設定（Kawaii Physics）](https://techblog.sumelagi.co.jp/unrealengine/147/)
- [【UE4】Kawaii Physicsチュートリアル#1](https://www.youtube.com/watch?v=hlgXuVML_is)
- [How To Setup Kawaii Physics in Unreal Engine 5](https://dev.epicgames.com/community/learning/tutorials/d1Z9/unreal-engine-how-to-setup-kawaii-physics-in-unreal)
- [５分でわかるKawaii Physicsの使い方！【UE5】【tutorial】](https://www.youtube.com/watch?v=TliP9vSxm4c)
- [The Hidden Physics “Engine” Behind Unreal's Most Stylish Games ...](https://www.youtube.com/watch?v=9ThmoMHnHhw)

## サンプル

<table>
  <tr>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/damping.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/damping.jpg" alt="Damping" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/damping.mp4">▶ Damping（02_PhysicsSettings）</a>
    </td>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/simple-world-collision.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/simple-world-collision.jpg" alt="Simple World Collision" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/simple-world-collision.mp4">▶ Simple World Collision（03_Collision）</a>
    </td>
  </tr>
  <tr>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/procedural-wind-components.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/procedural-wind-components.jpg" alt="Procedural Wind" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/procedural-wind-components.mp4">▶ Procedural Wind（04_Forces）</a>
    </td>
    <td align="center">
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/sync-bone.mp4">
        <img src="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/sync-bone.jpg" alt="SyncBone" width="400">
      </a><br>
      <a href="https://pafuhana1213.github.io/KawaiiPhysics-Portal/video/sample/sync-bone.mp4">▶ SyncBone（05_Advanced）</a>
    </td>
  </tr>
</table>

*各サムネイルをクリックすると動画が再生されます。*

このリポジトリには、機能別サンプル（`L_KPS_AllExamples`・`Examples/`）とキャラクターセットアップを含むサンプルプロジェクト（**UE 5.8**）を同梱しています。開き方やサンプル一覧、PIEでの操作方法は公式ドキュメントをご覧ください。

- [公式サンプルを動かす](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/getting-started/sample-project)
- [機能別サンプル一覧・操作方法](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/getting-started/feature-samples)

### 使用キャラクター

- **Grayちゃん**（rarihoma）
- **TA式 鷺宮カノ**：[株式会社TA様](https://xta.co.jp/)よりご提供
  - Copyright (c) 2025 株式会社TA All rights reserved
  - 利用規約：https://uzurig.com/ja/terms_of_use_jp/

### MCP（Experimental）

サンプルプロジェクトではUE 5.8のExperimentalプラグイン **Unreal MCP** を有効にしており、MCPクライアントからエディタを操作できます。ノードの編集・チェック・PIE検証・スカート調整を支援する専用のToolset（`KawaiiPhysicsToolset`）とAgent Skill（`KawaiiPhysicsSetupSkill`）を同梱しています。

セットアップ手順や利用できる機能については、[MCPドキュメント（KawaiiPhysics Portal）](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/api/mcp)を参照してください。

## 採用実績

多くのプロジェクトで採用されています！

- **[採用実績一覧](https://pafuhana1213.github.io/KawaiiPhysics-Portal/adoption)**
- あなたの作品もぜひ[こちら](https://github.com/pafuhana1213/KawaiiPhysics/discussions/65)で教えてください！
- X（Twitter）で作品を共有する際は、ぜひハッシュタグ **[#KawaiiPhysics](https://twitter.com/search?q=%23kawaiiphysics&src=typed_query&f=live)** をお使いください！

## 関連ツール

- [VRM SpringBoneをKawaiiPhysicsに変換するツール](https://yumetengu.booth.pm/items/7943387)

## ライセンス

[MIT License](https://github.com/pafuhana1213/KawaiiPhysics/blob/master/LICENSE)

## 作者

[おかず @pafuhana1213](https://twitter.com/pafuhana1213)

## 更新履歴

- [Announcements - アナウンス](https://github.com/pafuhana1213/KawaiiPhysics/discussions/categories/announcements-%E3%82%A2%E3%83%8A%E3%82%A6%E3%83%B3%E3%82%B9)
- [更新履歴 - Changelog (KawaiiPhysics Portal)](https://pafuhana1213.github.io/KawaiiPhysics-Portal/docs/changelog)

---

## よろしければご支援を！

このプラグインが、皆さんのUEプロジェクトに少しでも役立っていれば、とても嬉しいです。

開発は私個人が趣味と実益を兼ねて、開発時間の確保やコーヒー代を自腹でやりくりしながら進めています☕  
もし「なかなか良いじゃん！」と思っていただけたら、FABでの購入やGitHub Sponsorsで応援していただけると、  
開発を続ける上で大きな励みになります（[FABでの販売開始に関する経緯はこちら](https://github.com/pafuhana1213/KawaiiPhysics/discussions/170)）。

[💖 **FABで購入する**](https://www.fab.com/ja/listings/f870c07e-0a02-4a78-a888-e52a22794572)  
[💖 **GitHub Sponsorsで応援する**](https://github.com/sponsors/pafuhana1213)
