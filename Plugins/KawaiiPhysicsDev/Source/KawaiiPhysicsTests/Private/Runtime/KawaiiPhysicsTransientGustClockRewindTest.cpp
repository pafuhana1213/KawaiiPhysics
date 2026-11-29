// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "KawaiiPhysicsTransientGustFixture.h"
#include "KawaiiPhysicsTestGameplayTags.h"

namespace KawaiiPhysicsTransientGustClockRewindTestPrivate
{
KP_DEFINE_TEST_GAMEPLAY_TAG_STATIC(TAG_KawaiiPhysicsGustClockRewind, "KawaiiPhysics.Test.Regression.A");

using KawaiiPhysicsTransientGustFixture::ComputeFrameCount;
using KawaiiPhysicsTransientGustFixture::FGustSnapshot;
using KawaiiPhysicsTransientGustFixture::FrameDt;
using KawaiiPhysicsTransientGustFixture::FScenario;
using KawaiiPhysicsTransientGustFixture::FScenarioOptions;
using KawaiiPhysicsTransientGustFixture::GetGustDeadlineFrames;
using KawaiiPhysicsTransientGustFixture::GetLongWaitFrames;
using KawaiiPhysicsTransientGustFixture::GustHoldTime;
using KawaiiPhysicsTransientGustFixture::GustStrength;
using KawaiiPhysicsTransientGustFixture::GustTotalTime;

// 突風の前に元の時計を進めておく時間と、突風の開始時に下回ってはいけない時刻
static constexpr float SourceLeadTime = 2.5f;
static constexpr float MinSourceTime = 2.0f;
// 突風の途中で時計を巻き戻すフレーム（突風の合計時間の内側）
static constexpr int32 RewindFrame = 10;
// 減衰中に 1 フレームずれると 0.4 以上変わるので、丸めだけを許す
static constexpr float EnvelopeTolerance = 0.05f;

enum class ERewindSetup : uint8
{
	// 突風の途中で Publisher の ResetDynamics(ResetPhysics) を呼ぶ
	PublisherResetDynamics,
	// 突風の途中で、Publisher の無い Auto に時計の若い Publisher が現れる
	YoungerPublisherAdopted,
	// 対照: Shared の風を有効なまま保つ
	SharedActive,
	// 対照: Local の風を有効なまま保つ
	LocalActive,
};

struct FRewindCase
{
	ERewindSetup Setup = ERewindSetup::SharedActive;
	float RiseTime = 0.0f;
	bool bRealTime = false;
};

static const TCHAR* GetSetupName(const ERewindSetup Setup)
{
	switch (Setup)
	{
	case ERewindSetup::PublisherResetDynamics: return TEXT("Publisher の ResetDynamics");
	case ERewindSetup::YoungerPublisherAdopted: return TEXT("時計の若い Publisher の採用");
	case ERewindSetup::SharedActive: return TEXT("Shared 有効のまま");
	default: return TEXT("Local 有効のまま");
	}
}

static FString DescribeCase(const FRewindCase& Case)
{
	return FString::Printf(TEXT("[%s / Rise=%.2f / %s]"), GetSetupName(Case.Setup), Case.RiseTime,
		Case.bRealTime ? TEXT("実秒") : TEXT("風の時間"));
}

static bool IsRewindSetup(const ERewindSetup Setup)
{
	return Setup == ERewindSetup::PublisherResetDynamics || Setup == ERewindSetup::YoungerPublisherAdopted;
}

static FScenarioOptions MakeScenarioOptions(const ERewindSetup Setup)
{
	FScenarioOptions Result;
	Result.SharedTag = TAG_KawaiiPhysicsGustClockRewind;
	switch (Setup)
	{
	case ERewindSetup::PublisherResetDynamics:
	case ERewindSetup::SharedActive:
		Result.WindSource = EKawaiiPhysicsProceduralWindSource::Shared;
		Result.bRunPublisher = true;
		break;
	case ERewindSetup::YoungerPublisherAdopted:
		Result.WindSource = EKawaiiPhysicsProceduralWindSource::Auto;
		// 既定の間隔では採用が突風の終わりより後になり得るので、現れたフレームで採用させる
		Result.ConsoleVariables.Add(
			{TEXT("a.AnimNode.KawaiiPhysics.SharedPublisher.AutoResolveInterval"), TEXT("1")});
		break;
	default:
		break;
	}
	return Result;
}

// 開始から Elapsed 秒後の突風の強さ。Rise → Hold → Decay の台形
static float ComputeExpectedGust(const float RiseTime, const float Elapsed)
{
	if (Elapsed < RiseTime)
	{
		return GustStrength * Elapsed / RiseTime;
	}
	if (Elapsed < RiseTime + GustHoldTime)
	{
		return GustStrength;
	}
	const float DecayTime = GustTotalTime - GustHoldTime - RiseTime;
	return GustStrength * FMath::Clamp((GustTotalTime - Elapsed) / DecayTime, 0.0f, 1.0f);
}

// 突風が始まる前に、元の時計が十分進み、Publisher の採用の有無が条件どおりであること
static bool PrepareScenario(FAutomationTestBase& Test, FScenario& Scenario, const FString& Label)
{
	Scenario.StepFrames(ComputeFrameCount(SourceLeadTime));
	const auto* SourceWind = Scenario.GetSourceWind();
	if (!Test.TestTrue(*(Label + TEXT(" 前提: ボーンと風がある")), Scenario.NodeFixture.Node.ModifyBones.Num() > 1 &&
		SourceWind && SourceWind->RuntimeState.IsValid()))
	{
		return false;
	}
	bool bOk = Test.TestTrue(*(Label + TEXT(" 前提: 元の時計が十分進んでいる")),
		SourceWind->RuntimeState->Time >= MinSourceTime && SourceWind->RuntimeState->UnscaledTime >= MinSourceTime);
	bOk &= Test.TestEqual(*(Label + TEXT(" 前提: Shared Publisher の Entry を使っているか")),
		SourceWind->RuntimeState->SharedPublisherEntry.IsValid(), Scenario.bRunPublisher);
	return bOk;
}

// 元の時計を巻き戻す操作。元の風には、この後の Publisher の Update を消費側が採用したときに届く
static void ApplyRewind(FScenario& Scenario, const ERewindSetup Setup)
{
	if (Setup == ERewindSetup::PublisherResetDynamics)
	{
		Scenario.Publisher.ResetDynamics(ETeleportType::ResetPhysics);
	}
	else if (Setup == ERewindSetup::YoungerPublisherAdopted)
	{
		Scenario.bRunPublisher = true;
	}
}

struct FGustRun
{
	// 期限までの各フレームの値。添字はフレーム番号で、0 は要求の直前
	TArray<FGustSnapshot> Snapshots;
	FGustSnapshot AtLongWait;
	// 最初の評価の後に一時外力が持つ、要求を取り込んだときの元の時刻
	float SourceTimeAtRequest = 0.0f;
	float SourceUnscaledTimeAtRequest = 0.0f;
	float MaxEnvelopeError = 0.0f;
	int32 MaxEnvelopeErrorFrame = INDEX_NONE;
	float PeakUntilDeadline = 0.0f;
	float PeakAfterDeadline = 0.0f;
	int32 ReplayFrame = INDEX_NONE;
};

// 突風を要求し、期限を過ぎて長く待つまで進める。BeforeFrame は要求の後、各フレームを進める直前に呼ぶ
template <typename TBeforeFrame>
static bool RunGust(FAutomationTestBase& Test, FScenario& Scenario, const FRewindCase& Case, const FString& Label,
	TBeforeFrame&& BeforeFrame, FGustRun& OutRun)
{
	const int32 DeadlineFrame = GetGustDeadlineFrames();
	const int32 LongWaitFrame = GetLongWaitFrames();

	Scenario.RequestGust(Case.RiseTime, Case.bRealTime);
	OutRun.Snapshots.Add(Scenario.MakeSnapshot());
	for (int32 Frame = 1; Frame <= DeadlineFrame; ++Frame)
	{
		BeforeFrame(Frame);
		const FGustSnapshot Snapshot = Scenario.AdvanceGustTo(Frame);
		OutRun.Snapshots.Add(Snapshot);
		if (Frame == 1)
		{
			Test.AddInfo(Label + TEXT(" 開始 ") + Snapshot.ToString());
			if (!Test.TestEqual(*(Label + TEXT(" 前提: 一時外力が 1 件できる")), Snapshot.NumItems, 1) ||
				!Test.TestEqual(*(Label + TEXT(" 前提: 突風が 1 件ある")), Snapshot.NumGusts, 1))
			{
				return false;
			}
			const FKawaiiPhysicsTransientExternalForce& Item = Scenario.NodeFixture.Node.TransientForceStore.Items[0];
			OutRun.SourceTimeAtRequest = Item.SourceTimeAtRequest;
			OutRun.SourceUnscaledTimeAtRequest = Item.SourceUnscaledTimeAtRequest;
		}
		const float EnvelopeError = FMath::Abs(Snapshot.Gust - ComputeExpectedGust(Case.RiseTime, Frame * FrameDt));
		if (EnvelopeError > OutRun.MaxEnvelopeError)
		{
			OutRun.MaxEnvelopeError = EnvelopeError;
			OutRun.MaxEnvelopeErrorFrame = Frame;
		}
	}
	OutRun.PeakUntilDeadline = Scenario.PeakGust;

	// 巻き戻った時計が突風の開始時刻へ追いつくまで進め、その間に吹き直さないことを毎フレーム見る
	Scenario.PeakGust = 0.0f;
	for (int32 Frame = DeadlineFrame + 1; Frame <= LongWaitFrame; ++Frame)
	{
		if (Scenario.AdvanceGustTo(Frame).Gust > 0.0f && OutRun.ReplayFrame == INDEX_NONE)
		{
			OutRun.ReplayFrame = Frame;
		}
	}
	OutRun.PeakAfterDeadline = Scenario.PeakGust;
	OutRun.AtLongWait = Scenario.MakeSnapshot();
	return true;
}

static void AddGustRunInfo(FAutomationTestBase& Test, const FScenario& Scenario, const FGustRun& Run,
	const FGustSnapshot& BeforeRewind, const FGustSnapshot& AfterRewind, const FString& Label)
{
	Test.AddInfo(Label + TEXT(" 巻き戻しの直前 ") + BeforeRewind.ToString());
	Test.AddInfo(Label + TEXT(" 巻き戻しの直後 ") + AfterRewind.ToString());
	Test.AddInfo(Label + TEXT(" 期限 ") + Run.Snapshots.Last().ToString());
	Test.AddInfo(Label + TEXT(" 長く待った後 ") + Run.AtLongWait.ToString());
	Test.AddInfo(FString::Printf(
		TEXT("%s 片付いたフレーム %d（期限 %d、-1 は片付かない） / 最大の強さ 期限まで %.4f・期限後 %.4f / 吹き直したフレーム %d（-1 は吹き直さない） / 想定した強さとの差 最大 %.4f（%d フレーム目）"),
		*Label, Scenario.FirstEmptyFrame, GetGustDeadlineFrames(), Run.PeakUntilDeadline, Run.PeakAfterDeadline,
		Run.ReplayFrame, Run.MaxEnvelopeError, Run.MaxEnvelopeErrorFrame));
}

static void ValidateGustRun(FAutomationTestBase& Test, const FGustRun& Run, const FGustSnapshot& AfterRewind,
	const FString& Label)
{
	const FGustSnapshot& AtDeadline = Run.Snapshots.Last();
	Test.TestTrue(*(Label + TEXT(" 巻き戻しの直後も吹き続ける")), AfterRewind.Gust > 0.0f);
	Test.TestTrue(*(Label + TEXT(" 開始からの時間どおりの強さで吹く")), Run.MaxEnvelopeError <= EnvelopeTolerance);
	Test.TestEqual(*(Label + TEXT(" 期限までに一時外力が消える")), AtDeadline.NumItems, 0);
	Test.TestEqual(*(Label + TEXT(" 期限までに突風が終わる")), AtDeadline.NumGusts, 0);
	Test.TestEqual(*(Label + TEXT(" 期限後は突風の力が無い")), AtDeadline.Gust, 0.0f);
	Test.TestEqual(*(Label + TEXT(" 期限後に突風が吹き直さない")), Run.PeakAfterDeadline, 0.0f);
	Test.TestEqual(*(Label + TEXT(" 長く待った後に一時外力が残らない")), Run.AtLongWait.NumItems, 0);
	Test.TestEqual(*(Label + TEXT(" 長く待った後に突風の力が無い")), Run.AtLongWait.Gust, 0.0f);
}

static void RunRewindCase(FAutomationTestBase& Test, const FRewindCase& Case)
{
	const FString Label = DescribeCase(Case);
	FScenario Scenario(MakeScenarioOptions(Case.Setup));
	if (!PrepareScenario(Test, Scenario, Label))
	{
		return;
	}

	FGustRun Run;
	const bool bRan = RunGust(Test, Scenario, Case, Label, [&Scenario, &Case](const int32 Frame)
	{
		if (Frame == RewindFrame + 1)
		{
			ApplyRewind(Scenario, Case.Setup);
		}
	}, Run);
	if (!bRan)
	{
		return;
	}
	const FGustSnapshot& BeforeRewind = Run.Snapshots[RewindFrame];
	const FGustSnapshot& AfterRewind = Run.Snapshots[RewindFrame + 1];
	AddGustRunInfo(Test, Scenario, Run, BeforeRewind, AfterRewind, Label);

	// 巻き戻しが突風の吹いている間に起き、対照では起きていないこと
	const bool bTimeRewound = AfterRewind.SourceTime < BeforeRewind.SourceTime;
	const bool bUnscaledTimeRewound = AfterRewind.SourceUnscaledTime < BeforeRewind.SourceUnscaledTime;
	Test.TestTrue(*(Label + TEXT(" 前提: 巻き戻しの直前に吹いている")), BeforeRewind.Gust > 0.0f);
	Test.TestEqual(*(Label + TEXT(" 前提: 元の Time が巻き戻ったか")), bTimeRewound, IsRewindSetup(Case.Setup));
	Test.TestEqual(*(Label + TEXT(" 前提: 元の実秒が巻き戻ったか")), bUnscaledTimeRewound, IsRewindSetup(Case.Setup));
	ValidateGustRun(Test, Run, AfterRewind, Label);
}

// 突風を要求したフレームの中で、巻き戻りが元の風に届く位置
enum class EStartRewindTiming : uint8
{
	// 前のフレームで届いており、要求の取り込みは戻った後の時刻を見る
	BeforeConsume,
	// 要求の取り込みは戻る前の時刻を見て、最初の評価は戻った後の時刻を見る
	BetweenConsumeAndEvaluate,
	// 消費側の後に Publisher が評価され、最初の評価の次のフレームで届く
	AfterFirstEvaluate,
};

static const TCHAR* GetTimingName(const EStartRewindTiming Timing)
{
	switch (Timing)
	{
	case EStartRewindTiming::BeforeConsume: return TEXT("要求の取り込み前");
	case EStartRewindTiming::BetweenConsumeAndEvaluate: return TEXT("要求の取り込み後・最初の評価前");
	default: return TEXT("最初の評価後");
	}
}

static void RunStartOnRewindCase(FAutomationTestBase& Test, const FRewindCase& Case, const EStartRewindTiming Timing)
{
	const FString Label = DescribeCase(Case) + FString::Printf(TEXT("[%s]"), GetTimingName(Timing));
	FScenario Scenario(MakeScenarioOptions(Case.Setup));
	if (!PrepareScenario(Test, Scenario, Label))
	{
		return;
	}
	const FGustSnapshot Prepared = Scenario.MakeSnapshot();
	if (Timing == EStartRewindTiming::BeforeConsume)
	{
		ApplyRewind(Scenario, Case.Setup);
		Scenario.StepFrame();
	}

	FGustRun Run;
	const bool bRan = RunGust(Test, Scenario, Case, Label, [&Scenario, &Case, Timing](const int32 Frame)
	{
		if (Frame == 1 && Timing != EStartRewindTiming::BeforeConsume)
		{
			Scenario.bUpdatePublisherAfterNode = Timing == EStartRewindTiming::AfterFirstEvaluate;
			ApplyRewind(Scenario, Case.Setup);
		}
	}, Run);
	if (!bRan)
	{
		return;
	}

	// 巻き戻りが狙った位置で届いていること。取り込み時・最初の評価・次の評価の元の時刻で見分ける
	const FGustSnapshot& First = Run.Snapshots[1];
	const FGustSnapshot& Second = Run.Snapshots[2];
	const bool bRewoundBeforeConsume = Run.SourceTimeAtRequest < Prepared.SourceTime &&
		Run.SourceUnscaledTimeAtRequest < Prepared.SourceUnscaledTime;
	const bool bRewoundAtFirst = First.SourceTime < Run.SourceTimeAtRequest &&
		First.SourceUnscaledTime < Run.SourceUnscaledTimeAtRequest;
	const bool bRewoundAtSecond = Second.SourceTime < First.SourceTime &&
		Second.SourceUnscaledTime < First.SourceUnscaledTime;
	const bool bRewindAfterFirst = Timing == EStartRewindTiming::AfterFirstEvaluate;
	const FGustSnapshot& AfterRewind = bRewindAfterFirst ? Second : First;
	Test.AddInfo(FString::Printf(
		TEXT("%s 取り込み時の元の Time %.4f / 実秒 %.4f、2 フレーム目の元の Time %.4f / 実秒 %.4f"), *Label,
		Run.SourceTimeAtRequest, Run.SourceUnscaledTimeAtRequest, Second.SourceTime, Second.SourceUnscaledTime));
	AddGustRunInfo(Test, Scenario, Run, bRewindAfterFirst ? First : Prepared, AfterRewind, Label);

	Test.TestEqual(*(Label + TEXT(" 前提: 取り込み前に巻き戻ったか")), bRewoundBeforeConsume,
		Timing == EStartRewindTiming::BeforeConsume);
	Test.TestEqual(*(Label + TEXT(" 前提: 取り込みと最初の評価の間に巻き戻ったか")), bRewoundAtFirst,
		Timing == EStartRewindTiming::BetweenConsumeAndEvaluate);
	Test.TestEqual(*(Label + TEXT(" 前提: 最初の評価の後に巻き戻ったか")), bRewoundAtSecond, bRewindAfterFirst);
	ValidateGustRun(Test, Run, AfterRewind, Label);
}

static void RunStartOnRewindSetup(FAutomationTestBase& Test, const ERewindSetup Setup)
{
	for (const EStartRewindTiming Timing : {EStartRewindTiming::BeforeConsume,
		EStartRewindTiming::BetweenConsumeAndEvaluate, EStartRewindTiming::AfterFirstEvaluate})
	{
		for (const float RiseTime : {0.0f, 0.1f})
		{
			for (const bool bRealTime : {false, true})
			{
				FRewindCase Case;
				Case.Setup = Setup;
				Case.RiseTime = RiseTime;
				Case.bRealTime = bRealTime;
				RunStartOnRewindCase(Test, Case, Timing);
			}
		}
	}
}

static void RunRewindSetup(FAutomationTestBase& Test, const ERewindSetup Setup)
{
	for (const float RiseTime : {0.0f, 0.1f})
	{
		for (const bool bRealTime : {false, true})
		{
			FRewindCase Case;
			Case.Setup = Setup;
			Case.RiseTime = RiseTime;
			Case.bRealTime = bRealTime;
			RunRewindCase(Test, Case);
		}
	}
}

// 突風の途中で Publisher の ResetDynamics が時計を 0 に戻しても、突風が予定どおり終わり、吹き直さないこと
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustClockRewindResetDynamicsTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.ClockRewind.PublisherResetDynamics",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustClockRewindResetDynamicsTest::RunTest(const FString& Parameters)
{
	RunRewindSetup(*this, ERewindSetup::PublisherResetDynamics);
	return !HasAnyErrors();
}

// 突風の途中で Auto が Local から時計の若い Publisher へ移っても、突風が予定どおり終わり、吹き直さないこと
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustClockRewindYoungerPublisherTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.ClockRewind.YoungerPublisherAdopted",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustClockRewindYoungerPublisherTest::RunTest(const FString& Parameters)
{
	RunRewindSetup(*this, ERewindSetup::YoungerPublisherAdopted);
	return !HasAnyErrors();
}

// 突風を要求したフレームの前後で Publisher の ResetDynamics が時計を戻しても、突風がすぐ吹き、予定どおり終わること
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustClockRewindStartOnResetDynamicsTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.ClockRewind.StartOnRewindFrame.PublisherResetDynamics",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustClockRewindStartOnResetDynamicsTest::RunTest(const FString& Parameters)
{
	RunStartOnRewindSetup(*this, ERewindSetup::PublisherResetDynamics);
	return !HasAnyErrors();
}

// 突風を要求したフレームの前後で Auto が時計の若い Publisher へ移っても、突風がすぐ吹き、予定どおり終わること
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustClockRewindStartOnAdoptionTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.ClockRewind.StartOnRewindFrame.YoungerPublisherAdopted",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustClockRewindStartOnAdoptionTest::RunTest(const FString& Parameters)
{
	RunStartOnRewindSetup(*this, ERewindSetup::YoungerPublisherAdopted);
	return !HasAnyErrors();
}

// 対照: 時計が巻き戻らない Shared と Local では、同じ手順と同じ期限で終わること
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTransientGustClockRewindControlTest,
	"KawaiiPhysics.ProceduralWind.GustInherit.ClockRewind.Controls",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransientGustClockRewindControlTest::RunTest(const FString& Parameters)
{
	RunRewindSetup(*this, ERewindSetup::SharedActive);
	RunRewindSetup(*this, ERewindSetup::LocalActive);
	return !HasAnyErrors();
}

} // namespace KawaiiPhysicsTransientGustClockRewindTestPrivate

#endif
