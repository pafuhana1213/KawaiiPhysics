// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "KawaiiPhysicsDeveloperSettings.h"
#include "KawaiiPhysicsHairNodeFixture.h"
#include "Misc/MemStack.h"

// 再生を一時停止した（dt=0 の）ABP プレビューでノードを選択すると、エディタがプレビュー側の ModifyBones を空にして作り直させる。
// 作り直したボーンをシミュレーションせずに出力しても落ちず、再生を再開してもポーズから飛ばないことを確かめる。
namespace KawaiiPhysicsPausedReinitTestPrivate
{
	using namespace KawaiiPhysicsHairNodeFixture;

	struct FScopedFixedSubstepping
	{
		UKawaiiPhysicsDeveloperSettings* Settings = GetMutableDefault<UKawaiiPhysicsDeveloperSettings>();
		bool bOld = Settings->bUseFixedSubstepping;

		explicit FScopedFixedSubstepping(const bool bEnable) { Settings->bUseFixedSubstepping = bEnable; }
		~FScopedFixedSubstepping() { Settings->bUseFixedSubstepping = bOld; }
	};

	void Run(FFixture& Fixture, const int32 NumFrames)
	{
		FComponentSpacePoseContext Context(Fixture.Proxy.Get());
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			Fixture.Evaluate(Context);
		}
	}

	double MaxOutputDeviationFromPose(const FFixture& Fixture)
	{
		double Max = 0.0;
		for (const FKawaiiPhysicsModifyBone& Bone : Fixture.Node.ModifyBones)
		{
			Max = FMath::Max(Max, FVector::Dist(Bone.OutputLocation, Bone.PoseLocation));
		}
		return Max;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsPausedReinitTest,
	"KawaiiPhysics.Runtime.PausedPreviewReinit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsPausedReinitTest::RunTest(const FString& Parameters)
{
	using namespace KawaiiPhysicsPausedReinitTestPrivate;

	bool bOk = true;
	for (const bool bFixed : {true, false})
	{
		FScopedFixedSubstepping Scoped(bFixed);
		FMemMark MemMark(FMemStack::Get());
		const FString Label = bFixed ? TEXT("FixedSubstep") : TEXT("Legacy");

		FFixture Fixture(FCase{TEXT("PausedReinit"), 60, 0, EFilterLayout::None});
		Fixture.Node.Gravity = FVector(980.0, 0.0, 0.0);
		Run(Fixture, 10);

		// 一時停止中にノードを選択した状態（UAnimGraphNode_KawaiiPhysics::CopyNodeDataToPreviewNode と同じ）
		const float PlayingDt = Fixture.FrameDt;
		Fixture.FrameDt = 0.0f;
		Fixture.Node.ModifyBones.Empty();
		Run(Fixture, 2);

		bOk &= TestEqual(FString::Printf(TEXT("%s: bones are rebuilt while paused"), *Label),
			Fixture.Node.ModifyBones.Num(), GSimBones + 1);
		bOk &= TestTrue(FString::Printf(TEXT("%s: paused output is finite"), *Label), Fixture.OutputsAllBonesFinite());
		bOk &= TestTrue(FString::Printf(TEXT("%s: root bone is kinematic while paused"), *Label),
			Fixture.Node.ModifyBones.Num() > 0 && Fixture.Node.ModifyBones[0].bSkipSimulate);
		bOk &= TestTrue(FString::Printf(TEXT("%s: paused output stays on the pose"), *Label),
			MaxOutputDeviationFromPose(Fixture) < 1.0e-3);

		// 再開した最初のフレームで、作り直したボーンが原点側へ引かれない
		Fixture.FrameDt = PlayingDt;
		Run(Fixture, 1);
		const double ResumeDeviation = MaxOutputDeviationFromPose(Fixture);
		AddInfo(FString::Printf(TEXT("%s: deviation on resume %.4f cm"), *Label, ResumeDeviation));
		bOk &= TestTrue(FString::Printf(TEXT("%s: resumed output is finite"), *Label), Fixture.OutputsAllBonesFinite());
		bOk &= TestTrue(FString::Printf(TEXT("%s: resumed output stays near the pose (%.4f cm)"), *Label,
			ResumeDeviation), ResumeDeviation < 1.0);
	}
	return bOk;
}

#endif
