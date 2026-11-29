// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "KawaiiPhysicsNodeFixture.h"
#include "ExternalForces/KawaiiPhysicsExternalForce_ProceduralWind.h"
#include "AnimNode_KawaiiPhysicsSharedPublisher.h"
#include "KawaiiPhysicsTestGameplayTags.h"
#include "Animation/AnimInstanceProxy.h"

namespace KawaiiPhysicsTransientGustDisabledPublisherTestPrivate
{
KP_DEFINE_TEST_GAMEPLAY_TAG_STATIC(TAG_KawaiiPhysicsGustDisabledPublisher, "KawaiiPhysics.Test.Regression.A");

static constexpr float FrameDt = 1.0f / 60.0f;
static constexpr float GustStrength = 10.0f;
static constexpr float GustTotalTime = 0.5f;
static constexpr float GustHoldTime = 0.1f;
// 突風が終わってから一時外力を片付けるまでの猶予
static constexpr float CleanupMargin = 0.2f;
// 時刻の丸めと、Publisher から消費側へ届くまでの遅れの分
static constexpr int32 ExtraFrames = 5;
// 突風の途中で無効化するフレームと、停止を要求するフレーム（どちらも突風の合計時間の内側）
static constexpr int32 DisableFrame = 10;
static constexpr int32 StopFrame = 15;
static constexpr float StopBlendOutTime = 0.2f;

enum class EWindSetup : uint8
{
	// 対照: Shared の風を有効なまま保つ
	SharedActive,
	// Publisher の Enabled を false にする
	SharedPublisherDisabled,
	// Shared Wind の bIsEnabled を false にする
	SharedWindDisabled,
	// 対照: Local の風を有効なまま保つ
	LocalActive,
	// 対照: Local の風の bIsEnabled を false にする
	LocalWindDisabled,
};

struct FGustCase
{
	EWindSetup Setup = EWindSetup::SharedActive;
	bool bDisableBeforeStart = false;
	float RiseTime = 0.0f;
	bool bRealTime = false;
};

static bool IsSharedSetup(const EWindSetup Setup)
{
	return Setup == EWindSetup::SharedActive || Setup == EWindSetup::SharedPublisherDisabled ||
		Setup == EWindSetup::SharedWindDisabled;
}

static const TCHAR* GetSetupName(const EWindSetup Setup)
{
	switch (Setup)
	{
	case EWindSetup::SharedActive: return TEXT("Shared 有効のまま");
	case EWindSetup::SharedPublisherDisabled: return TEXT("Publisher Enabled=false");
	case EWindSetup::SharedWindDisabled: return TEXT("Shared Wind bIsEnabled=false");
	case EWindSetup::LocalActive: return TEXT("Local 有効のまま");
	default: return TEXT("Local bIsEnabled=false");
	}
}

static FString DescribeCase(const FGustCase& Case)
{
	return FString::Printf(TEXT("[%s / %s / Rise=%.2f / %s]"), GetSetupName(Case.Setup),
		Case.bDisableBeforeStart ? TEXT("無効化→開始") : TEXT("開始→途中で無効化"), Case.RiseTime,
		Case.bRealTime ? TEXT("実秒") : TEXT("風の時間"));
}

// ceil は float の丸めで 1 フレーム増減し得るので、どちらでも ExtraFrames の内側に収まる
static int32 ComputeFrameCount(const float Seconds)
{
	return FMath::CeilToInt(Seconds / FrameDt);
}

static int32 GetGustDeadlineFrames()
{
	return ComputeFrameCount(GustTotalTime + CleanupMargin) + ExtraFrames;
}

// 突風の合計時間の 10 倍以上、かつ 5 秒以上
static int32 GetLongWaitFrames()
{
	return ComputeFrameCount(FMath::Max(GustTotalTime * 10.0f, 5.0f)) + GetGustDeadlineFrames();
}

struct FGustSnapshot
{
	int32 Frame = 0;
	int32 NumItems = 0;
	int32 NumGusts = 0;
	float Gust = 0.0f;
	float SourceTime = 0.0f;
	float SourceUnscaledTime = 0.0f;
	double TipDisplacement = 0.0;

	FString ToString() const
	{
		return FString::Printf(
			TEXT("%d フレーム目: 一時外力 %d 件 / 突風 %d 件 / 強さ %.4f / 元の Time %.4f / 元の実秒 %.4f / 先端のずれ %.4f"),
			Frame, NumItems, NumGusts, Gust, SourceTime, SourceUnscaledTime, TipDisplacement);
	}
};

// Publisher の PreUpdate → Update_AnyThread と、ノードの PreUpdate → UpdateInternal → Evaluate を同じ時刻で 1 フレームずつ進める
struct FGustScenario
{
	EWindSetup Setup;
	KawaiiPhysicsNodeFixture::FFixture NodeFixture;
	FAnimNode_KawaiiPhysicsSharedPublisher Publisher;
	double GameTime = 0.0;
	// 突風を要求してから評価したフレーム数
	int32 GustFrame = 0;
	int32 FirstEmptyFrame = INDEX_NONE;
	float PeakGust = 0.0f;

	static KawaiiPhysicsNodeFixture::FOptions MakeOptions(const EWindSetup InSetup)
	{
		KawaiiPhysicsNodeFixture::FOptions Result;
		Result.Bones = KawaiiPhysicsNodeFixture::BuildVerticalChain(2);
		Result.FrameDt = FrameDt;
		Result.bPreUpdateEveryFrame = true;
		Result.ConfigureNode = [InSetup](FAnimNode_KawaiiPhysics& AnimNode)
		{
			AnimNode.RootBone.BoneName = TEXT("root");
			AnimNode.WarmUpFrames = 0;
			AnimNode.Gravity = FVector::ZeroVector;
			auto& SourceWind =
				KawaiiPhysicsNodeFixture::AddExternalForce<FKawaiiPhysics_ExternalForce_ProceduralWind>(AnimNode);
			SourceWind.WindDirection = FVector::ForwardVector;
			if (IsSharedSetup(InSetup))
			{
				SourceWind.WindSource = EKawaiiPhysicsProceduralWindSource::Shared;
				SourceWind.SharedWindTag = TAG_KawaiiPhysicsGustDisabledPublisher;
			}
		};
		return Result;
	}

	explicit FGustScenario(const EWindSetup InSetup)
		: Setup(InSetup)
		, NodeFixture(MakeOptions(InSetup))
	{
		Publisher.SharedGroupTag = TAG_KawaiiPhysicsGustDisabledPublisher;
		Publisher.SharedWind.WindDirection = FVector::ForwardVector;
		Publisher.SharedWind.EnsureRuntimeState();
	}

	FKawaiiPhysics_ExternalForce_ProceduralWind* GetSourceWind()
	{
		return NodeFixture.Node.ExternalForces[0].GetMutablePtr<FKawaiiPhysics_ExternalForce_ProceduralWind>();
	}

	void SetWindEnabled(const bool bNewEnabled)
	{
		switch (Setup)
		{
		case EWindSetup::SharedPublisherDisabled: Publisher.bEnabled = bNewEnabled; break;
		case EWindSetup::SharedWindDisabled: Publisher.SharedWind.bIsEnabled = bNewEnabled; break;
		case EWindSetup::LocalWindDisabled: GetSourceWind()->bIsEnabled = bNewEnabled; break;
		default: break;
		}
	}

	void StepFrame()
	{
		// 期限切れの判定は GFrameCounter を見るので、実際と同じく 1 フレームに 1 つ進める
		++GFrameCounter;
		GameTime += FrameDt;
		NodeFixture.World->TimeSeconds = GameTime;
		if (IsSharedSetup(Setup))
		{
			Publisher.PreUpdate(NodeFixture.Anim);
			FAnimInstanceProxy PublisherProxy(NodeFixture.Anim);
			FAnimationUpdateContext Context(&PublisherProxy, FrameDt);
			Publisher.Update_AnyThread(Context);
		}
		NodeFixture.EvaluateFrame();
	}

	void StepFrames(const int32 FrameCount)
	{
		for (int32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			StepFrame();
		}
	}

	// コンポーネント一括の突風 API と同じ引数（全ての風を継承・方向も継承）でキューに積む
	int64 RequestGust(const FGustCase& Case)
	{
		GustFrame = 0;
		FirstEmptyFrame = INDEX_NONE;
		PeakGust = 0.0f;
		return NodeFixture.Node.RequestTransientGust(GustStrength, Case.RiseTime,
			GustTotalTime - GustHoldTime - Case.RiseTime, FVector::ZeroVector,
			FAnimNode_KawaiiPhysics::TransientGustInheritAllWinds, GustHoldTime,
			FAnimNode_KawaiiPhysics::GenerateTransientHandleId(), Case.bRealTime);
	}

	FGustSnapshot MakeSnapshot()
	{
		FGustSnapshot Snapshot;
		Snapshot.Frame = GustFrame;
		Snapshot.NumItems = NodeFixture.Node.TransientForceStore.Items.Num();
		for (FKawaiiPhysicsTransientExternalForce& Item : NodeFixture.Node.TransientForceStore.Items)
		{
			const auto* GustWind = Item.Force.GetMutablePtr<FKawaiiPhysics_ExternalForce_ProceduralWind>();
			if (GustWind && GustWind->RuntimeState.IsValid())
			{
				Snapshot.NumGusts += GustWind->RuntimeState->Gusts.Num;
				Snapshot.Gust += GustWind->RuntimeState->CachedGust;
			}
		}
		const auto* SourceWind = GetSourceWind();
		if (SourceWind && SourceWind->RuntimeState.IsValid())
		{
			Snapshot.SourceTime = SourceWind->RuntimeState->Time;
			Snapshot.SourceUnscaledTime = SourceWind->RuntimeState->UnscaledTime;
		}
		if (NodeFixture.Node.ModifyBones.Num() > 1)
		{
			const FKawaiiPhysicsModifyBone& TipBone = NodeFixture.Node.ModifyBones[1];
			Snapshot.TipDisplacement = (TipBone.Location - TipBone.PoseLocation).Size();
		}
		return Snapshot;
	}

	// 突風の要求から数えて EndFrame フレーム目まで進め、その時点の値を返す
	FGustSnapshot AdvanceGustTo(const int32 EndFrame)
	{
		while (GustFrame < EndFrame)
		{
			StepFrame();
			++GustFrame;
			const FGustSnapshot Snapshot = MakeSnapshot();
			PeakGust = FMath::Max(PeakGust, Snapshot.Gust);
			if (Snapshot.NumItems == 0 && FirstEmptyFrame == INDEX_NONE)
			{
				FirstEmptyFrame = GustFrame;
			}
		}
		return MakeSnapshot();
	}
};

// 有効な風で数フレーム進める。Shared ならここで Entry が解決していること
static bool PrepareScenario(FAutomationTestBase& Test, FGustScenario& Scenario, const FString& Label)
{
	Scenario.StepFrames(5);
	const auto* SourceWind = Scenario.GetSourceWind();
	if (!Test.TestTrue(*(Label + TEXT(" 前提: ボーンと風がある")), Scenario.NodeFixture.Node.ModifyBones.Num() > 1 &&
		SourceWind && SourceWind->RuntimeState.IsValid()))
	{
		return false;
	}
	bool bOk = Test.TestTrue(*(Label + TEXT(" 前提: 風の時計が進んでいる")), SourceWind->RuntimeState->Time > 0.0f);
	bOk &= Test.TestEqual(*(Label + TEXT(" 前提: Shared Publisher の Entry を使っているか")),
		SourceWind->RuntimeState->SharedPublisherEntry.IsValid(), IsSharedSetup(Scenario.Setup));
	return bOk;
}

// 無効化が消費側へ届き、Entry を保ったまま（期限切れの経路ではなく）無効になっていること
static bool ValidateDisabled(FAutomationTestBase& Test, FGustScenario& Scenario, const FString& Label)
{
	if (Scenario.Setup != EWindSetup::SharedPublisherDisabled && Scenario.Setup != EWindSetup::SharedWindDisabled)
	{
		return true;
	}
	const auto* SourceWind = Scenario.GetSourceWind();
	return Test.TestTrue(*(Label + TEXT(" 前提: 無効な Publisher の Entry を保っている")),
		SourceWind->RuntimeState->SharedPublisherEntry.IsValid() && SourceWind->RuntimeState->bPublisherWindDisabled);
}

// 突風を要求し、Case の順序で風を無効化する。終わると DisableFrame フレーム目か 1 フレーム目にいる
static int64 StartGustAndDisable(FAutomationTestBase& Test, FGustScenario& Scenario, const FGustCase& Case,
	const FString& Label)
{
	if (Case.bDisableBeforeStart)
	{
		Scenario.SetWindEnabled(false);
		Scenario.StepFrames(5);
		if (!ValidateDisabled(Test, Scenario, Label))
		{
			return 0;
		}
	}
	const int64 HandleId = Scenario.RequestGust(Case);
	const FGustSnapshot First = Scenario.AdvanceGustTo(1);
	Test.AddInfo(Label + TEXT(" ") + First.ToString());
	if (!Test.TestEqual(*(Label + TEXT(" 前提: 一時外力が 1 件できる")), First.NumItems, 1) ||
		!Test.TestEqual(*(Label + TEXT(" 前提: 突風が 1 件ある")), First.NumGusts, 1))
	{
		return 0;
	}
	if (!Case.bDisableBeforeStart)
	{
		const FGustSnapshot Before = Scenario.AdvanceGustTo(DisableFrame);
		Test.AddInfo(Label + TEXT(" 無効化の直前 ") + Before.ToString());
		if (!Test.TestTrue(*(Label + TEXT(" 前提: 無効化の直前に吹いている")), Before.Gust > 0.0f))
		{
			return 0;
		}
		Scenario.SetWindEnabled(false);
		Scenario.AdvanceGustTo(DisableFrame + 1);
		if (!ValidateDisabled(Test, Scenario, Label))
		{
			return 0;
		}
	}
	return HandleId;
}

// 無効のまま進めても、突風は合計時間 + 片付けの猶予 + 数フレームで終わるべき
static void RunEndCase(FAutomationTestBase& Test, const FGustCase& Case)
{
	const FString Label = DescribeCase(Case);
	FGustScenario Scenario(Case.Setup);
	if (!PrepareScenario(Test, Scenario, Label) || StartGustAndDisable(Test, Scenario, Case, Label) == 0)
	{
		return;
	}

	const int32 DeadlineFrame = GetGustDeadlineFrames();
	const FGustSnapshot AtDeadline = Scenario.AdvanceGustTo(DeadlineFrame);
	Test.AddInfo(Label + TEXT(" 期限 ") + AtDeadline.ToString());

	const int32 LongWaitFrame = GetLongWaitFrames();
	const FGustSnapshot AtLongWait = Scenario.AdvanceGustTo(LongWaitFrame);
	Test.AddInfo(Label + TEXT(" 無効のまま待った後 ") + AtLongWait.ToString());
	Test.AddInfo(FString::Printf(TEXT("%s 片付いたフレーム %d（期限 %d、-1 は片付かない） / 最大の強さ %.4f"),
		*Label, Scenario.FirstEmptyFrame, DeadlineFrame, Scenario.PeakGust));

	Test.TestEqual(*(Label + TEXT(" 期限までに一時外力が消える")), AtDeadline.NumItems, 0);
	Test.TestEqual(*(Label + TEXT(" 期限までに突風が終わる")), AtDeadline.NumGusts, 0);
	Test.TestEqual(*(Label + TEXT(" 期限後は突風の力が無い")), AtDeadline.Gust, 0.0f);
	Test.TestEqual(*(Label + TEXT(" 長く待った後に一時外力が残らない")), AtLongWait.NumItems, 0);
	Test.TestEqual(*(Label + TEXT(" 長く待った後に突風の力が無い")), AtLongWait.Gust, 0.0f);

	// 再び有効にしたときに、終わったはずの突風が吹き直さず、残っていても片付くこと
	Scenario.SetWindEnabled(true);
	Scenario.PeakGust = 0.0f;
	Scenario.FirstEmptyFrame = INDEX_NONE;
	const FGustSnapshot AtReenabled = Scenario.AdvanceGustTo(LongWaitFrame + DeadlineFrame);
	Test.AddInfo(Label + TEXT(" 再び有効にした後 ") + AtReenabled.ToString());
	Test.AddInfo(FString::Printf(TEXT("%s 再び有効にしてから片付くまで %d フレーム（-1 は片付かない） / その間の最大の強さ %.4f"),
		*Label, Scenario.FirstEmptyFrame == INDEX_NONE ? INDEX_NONE : Scenario.FirstEmptyFrame - LongWaitFrame,
		Scenario.PeakGust));
	Test.TestEqual(*(Label + TEXT(" 再び有効にしても突風が吹き直さない")), Scenario.PeakGust, 0.0f);
	Test.TestEqual(*(Label + TEXT(" 再び有効にした後に一時外力が残らない")), AtReenabled.NumItems, 0);
}

// 無効中のハンドル指定の停止で、BlendOutTime + 片付けの猶予 + 数フレームで消えるべき
static void RunStopCase(FAutomationTestBase& Test, const FGustCase& Case, const float BlendOutTime)
{
	const FString Label = DescribeCase(Case) + FString::Printf(TEXT("[Stop BlendOut=%.2f]"), BlendOutTime);
	FGustScenario Scenario(Case.Setup);
	if (!PrepareScenario(Test, Scenario, Label))
	{
		return;
	}
	const int64 HandleId = StartGustAndDisable(Test, Scenario, Case, Label);
	if (HandleId == 0)
	{
		return;
	}

	const FGustSnapshot BeforeStop = Scenario.AdvanceGustTo(StopFrame);
	Test.AddInfo(Label + TEXT(" 停止の直前 ") + BeforeStop.ToString());
	if (!Test.TestEqual(*(Label + TEXT(" 前提: 停止の直前に一時外力がある")), BeforeStop.NumItems, 1))
	{
		return;
	}
	Scenario.NodeFixture.Node.RequestStopTransientExternalForce(HandleId, BlendOutTime);

	// 即時停止は取り込んだフレームで消える
	const int32 DeadlineFrame = StopFrame +
		(BlendOutTime > 0.0f ? ComputeFrameCount(BlendOutTime + CleanupMargin) + ExtraFrames : 1);
	const FGustSnapshot AtDeadline = Scenario.AdvanceGustTo(DeadlineFrame);
	Test.AddInfo(Label + TEXT(" 停止の期限 ") + AtDeadline.ToString());
	const FGustSnapshot AtLongWait = Scenario.AdvanceGustTo(StopFrame + GetLongWaitFrames());
	Test.AddInfo(Label + TEXT(" 停止して待った後 ") + AtLongWait.ToString());
	Test.AddInfo(FString::Printf(TEXT("%s 停止から片付くまで %d フレーム（期限 %d、-1 は片付かない）"), *Label,
		Scenario.FirstEmptyFrame == INDEX_NONE ? INDEX_NONE : Scenario.FirstEmptyFrame - StopFrame,
		DeadlineFrame - StopFrame));

	Test.TestEqual(*(Label + TEXT(" 停止の期限までに一時外力が消える")), AtDeadline.NumItems, 0);
	Test.TestEqual(*(Label + TEXT(" 停止の期限後は突風の力が無い")), AtDeadline.Gust, 0.0f);
	Test.TestEqual(*(Label + TEXT(" 停止して待った後に一時外力が残らない")), AtLongWait.NumItems, 0);
	Test.TestEqual(*(Label + TEXT(" 停止して待った後に突風の力が無い")), AtLongWait.Gust, 0.0f);
}

template <typename TFunc>
static void ForEachEnvelope(FGustCase Case, TFunc&& Func)
{
	for (const float RiseTime : {0.0f, 0.1f})
	{
		for (const bool bRealTime : {false, true})
		{
			Case.RiseTime = RiseTime;
			Case.bRealTime = bRealTime;
			Func(Case);
		}
	}
}

// Publisher を無効にした後に始めた突風が、決まった時間で終わること
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustDisabledPublisherStartTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.DisabledPublisher.StartWhileDisabled",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustDisabledPublisherStartTest::RunTest(const FString& Parameters)
{
	for (const EWindSetup Setup : {EWindSetup::SharedPublisherDisabled, EWindSetup::SharedWindDisabled})
	{
		FGustCase Case;
		Case.Setup = Setup;
		Case.bDisableBeforeStart = true;
		ForEachEnvelope(Case, [this](const FGustCase& EnvelopeCase) { RunEndCase(*this, EnvelopeCase); });
	}
	return !HasAnyErrors();
}

// 突風の途中で Publisher を無効にしても、突風が決まった時間で終わること
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustDisabledPublisherDuringTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.DisabledPublisher.DisableDuringGust",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustDisabledPublisherDuringTest::RunTest(const FString& Parameters)
{
	for (const EWindSetup Setup : {EWindSetup::SharedPublisherDisabled, EWindSetup::SharedWindDisabled})
	{
		FGustCase Case;
		Case.Setup = Setup;
		ForEachEnvelope(Case, [this](const FGustCase& EnvelopeCase) { RunEndCase(*this, EnvelopeCase); });
	}
	return !HasAnyErrors();
}

// Publisher が無効の間でも、ハンドル指定の停止で突風が消えること
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustDisabledPublisherStopTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.DisabledPublisher.StopWhileDisabled",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustDisabledPublisherStopTest::RunTest(const FString& Parameters)
{
	for (const EWindSetup Setup : {EWindSetup::SharedPublisherDisabled, EWindSetup::SharedWindDisabled})
	{
		for (const bool bDisableBeforeStart : {true, false})
		{
			FGustCase Case;
			Case.Setup = Setup;
			Case.bDisableBeforeStart = bDisableBeforeStart;
			ForEachEnvelope(Case, [this](const FGustCase& EnvelopeCase)
			{
				RunStopCase(*this, EnvelopeCase, StopBlendOutTime);
				RunStopCase(*this, EnvelopeCase, 0.0f);
			});
		}
	}
	return !HasAnyErrors();
}

// 対照: Publisher が有効なまま、または Wind Source = Local なら、同じ手順と同じ期限で終わること
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustDisabledPublisherControlTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.DisabledPublisher.Controls",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustDisabledPublisherControlTest::RunTest(const FString& Parameters)
{
	for (const EWindSetup Setup : {EWindSetup::SharedActive, EWindSetup::LocalActive, EWindSetup::LocalWindDisabled})
	{
		for (const bool bDisableBeforeStart : {true, false})
		{
			FGustCase Case;
			Case.Setup = Setup;
			Case.bDisableBeforeStart = bDisableBeforeStart;
			ForEachEnvelope(Case, [this](const FGustCase& EnvelopeCase)
			{
				RunEndCase(*this, EnvelopeCase);
				RunStopCase(*this, EnvelopeCase, StopBlendOutTime);
				RunStopCase(*this, EnvelopeCase, 0.0f);
			});
		}
	}
	return !HasAnyErrors();
}

} // namespace KawaiiPhysicsTransientGustDisabledPublisherTestPrivate

#endif
