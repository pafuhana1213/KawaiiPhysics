// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "KawaiiPhysicsNodeFixture.h"
#include "Misc/AutomationTest.h"

namespace KawaiiPhysicsSubdivisionNonContactTestPrivate
{

constexpr int32 BoneCount = 5;
constexpr int32 FrameCount = 48;
constexpr double PositionTolerance = 1e-5;
constexpr double RotationTolerance = 1e-4;

// 修正前は Simulate が衝突専用ダミーを親として前ステップの位置を読み、Stiffness が (1−α) 倍に弱まり、
// 非接触の鎖でも垂れ下がり方が分割数によって変わっていた。
KawaiiPhysicsNodeFixture::FOptions MakeOptions(const int32 SubdivisionCount, const bool bDensify,
	const float DummyBoneLength, const bool bFixed)
{
	KawaiiPhysicsNodeFixture::FOptions Options;
	Options.Bones = KawaiiPhysicsNodeFixture::BuildVerticalChain(BoneCount, FVector(10.0, 0.0, 0.0));
	Options.GetComponentTransform = [](const int32 Frame)
	{
		const int32 MovingFrames = FMath::Clamp(Frame - 8, 0, 16);
		return FTransform(FVector(0.0, 0.35 * MovingFrames, 0.0));
	};
	Options.ConfigureDeveloperSettings = [bFixed](UKawaiiPhysicsDeveloperSettings& Settings)
	{
		Settings.bUseFixedSubstepping = bFixed;
	};
	Options.ConfigureNode = [SubdivisionCount, bDensify, DummyBoneLength](FAnimNode_KawaiiPhysics& Node)
	{
		Node.RootBone.BoneName = TEXT("root");
		Node.DummyBoneLength = DummyBoneLength;
		Node.WarmUpFrames = 0;
		Node.bNeedWarmUp = false;
		Node.bAllowWorldCollision = false;
		Node.bUseSimpleWorldCollision = false;
		Node.Gravity = FVector(0.0, 0.0, -980.0);
		Node.PhysicsSettings.Damping = 0.15f;
		Node.PhysicsSettings.Stiffness = 0.1f;
		Node.PhysicsSettings.Radius = 1.0f;
		Node.BoneSubdivisionCount = SubdivisionCount;
		Node.bBoneSubdivisionCollisionOnly = true;
		Node.bBoneSubdivisionDensifyByRadius = bDensify;
	};
	return Options;
}

bool CollectTransforms(FAutomationTestBase& Test, KawaiiPhysicsNodeFixture::FFixture& Fixture,
	const FString& Mode, const int32 Frame, TArray<FTransform>& Transforms)
{
	const TArray<FBoneTransform>& Output = Fixture.EvaluateFrame(Frame);
	if (!Test.TestEqual(FString::Printf(TEXT("%s frame %d: 実ボーン出力数"), *Mode, Frame), Output.Num(), BoneCount))
	{
		return false;
	}
	Transforms.SetNum(BoneCount);
	bool Seen[BoneCount] = {};
	for (const FBoneTransform& Bone : Output)
	{
		const int32 Index = Bone.BoneIndex.GetInt();
		if (!Test.TestTrue(FString::Printf(TEXT("%s frame %d bone %d: 実ボーン index"), *Mode, Frame, Index),
			Index >= 0 && Index < BoneCount && !Seen[Index]))
		{
			return false;
		}
		Seen[Index] = true;
		Transforms[Index] = Bone.Transform;
	}
	return true;
}

int32 CountInterBoneDummies(const KawaiiPhysicsNodeFixture::FFixture& Fixture)
{
	int32 Count = 0;
	for (const FKawaiiPhysicsModifyBone& Bone : Fixture.Node.ModifyBones)
	{
		Count += Bone.bInterBoneDummy ? 1 : 0;
	}
	return Count;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsSubdivisionCollisionOnlyNonContactTest,
	"KawaiiPhysics.Simulation.Subdivision.CollisionOnlyNonContactMatchesNoSubdivision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsSubdivisionCollisionOnlyNonContactTest::RunTest(const FString& Parameters)
{
	for (const bool bFixed : {true, false})
	{
		KawaiiPhysicsNodeFixture::FScopedDeveloperSettings Scoped([bFixed](UKawaiiPhysicsDeveloperSettings& Settings)
		{
			Settings.bUseFixedSubstepping = bFixed;
		});
		const FString Mode = bFixed ? TEXT("FixedSubstep") : TEXT("Legacy");
		KawaiiPhysicsNodeFixture::FFixture AFixture(MakeOptions(0, false, 0.0f, bFixed));
		KawaiiPhysicsNodeFixture::FFixture BFixture(MakeOptions(1, false, 0.0f, bFixed));
		KawaiiPhysicsNodeFixture::FFixture CFixture(MakeOptions(1, true, 0.0f, bFixed));
		KawaiiPhysicsNodeFixture::FFixture DFixture(MakeOptions(2, false, 0.0f, bFixed));
		KawaiiPhysicsNodeFixture::FFixture EBaselineFixture(MakeOptions(0, false, 5.0f, bFixed));
		KawaiiPhysicsNodeFixture::FFixture EFixture(MakeOptions(1, false, 5.0f, bFixed));
		TArray<FTransform> A, B, C, D, EBaseline, E;
		FVector InitialTip = FVector::ZeroVector;
		FVector MovingTip = FVector::ZeroVector;

		for (int32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			if (!CollectTransforms(*this, AFixture, Mode + TEXT(" A"), Frame, A) ||
				!CollectTransforms(*this, BFixture, Mode + TEXT(" B"), Frame, B) ||
				!CollectTransforms(*this, CFixture, Mode + TEXT(" C"), Frame, C) ||
				!CollectTransforms(*this, DFixture, Mode + TEXT(" D"), Frame, D) ||
				!CollectTransforms(*this, EBaselineFixture, Mode + TEXT(" E baseline"), Frame, EBaseline) ||
				!CollectTransforms(*this, EFixture, Mode + TEXT(" E"), Frame, E))
			{
				return false;
			}

			if (Frame == 0)
			{
				InitialTip = A.Last().GetLocation();
				const int32 BasicDummyCount = CountInterBoneDummies(BFixture);
				if (!TestTrue(Mode + TEXT(" B: 衝突専用ダミーが生成された"), BasicDummyCount > 0) ||
					!TestTrue(Mode + TEXT(" C: 半径によるダミーが追加された"), CountInterBoneDummies(CFixture) > BasicDummyCount) ||
					!TestTrue(Mode + TEXT(" D: 複数ダミーが生成された"), CountInterBoneDummies(DFixture) > BasicDummyCount) ||
					!TestTrue(Mode + TEXT(" E: 末端区間も分割された"), CountInterBoneDummies(EFixture) > BasicDummyCount))
				{
					return false;
				}
			}
			if (Frame == 24)
			{
				MovingTip = A.Last().GetLocation();
			}

			// 修正後は実ボーンの計算にダミーが入らないので差は本来 0。許容誤差は浮動小数の演算順の差だけを見込む。
			const auto Compare = [this, &Mode, Frame](const TArray<FTransform>& Baseline,
				const TArray<FTransform>& Subdivided, const TCHAR* Configuration)
			{
				for (int32 BoneIndex = 0; BoneIndex < BoneCount; ++BoneIndex)
				{
					const double PositionError = FVector::Dist(Baseline[BoneIndex].GetLocation(), Subdivided[BoneIndex].GetLocation());
					const double RotationError = Baseline[BoneIndex].GetRotation().AngularDistance(Subdivided[BoneIndex].GetRotation());
					if (PositionError > PositionTolerance)
					{
						AddError(FString::Printf(TEXT("%s %s frame %d bone %d: 位置差 %.9f cm"),
							Configuration, *Mode, Frame, BoneIndex, PositionError));
					}
					if (RotationError > RotationTolerance)
					{
						AddError(FString::Printf(TEXT("%s %s frame %d bone %d: 回転差 %.9f rad"),
							Configuration, *Mode, Frame, BoneIndex, RotationError));
					}
				}
			};
			Compare(A, B, TEXT("B count=1"));
			Compare(A, C, TEXT("C densified"));
			Compare(A, D, TEXT("D count=2"));
			Compare(EBaseline, E, TEXT("E tip=5"));
		}
		TestTrue(Mode + TEXT(" 対照: 重力とコンポーネント移動で先端が動いた"),
			FVector::Dist(InitialTip, MovingTip) > 0.1);
	}
	return true;
}

} // namespace KawaiiPhysicsSubdivisionNonContactTestPrivate

#endif
