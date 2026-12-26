// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "ExternalForces/KawaiiPhysicsExternalForce_Curve.h"
#include "KawaiiPhysicsNodeFixture.h"

#include <limits>

// NaN / Inf が 1 フレームだけ入っても、入力が戻ればノードが自分で復帰することを確かめる。
// 乱れの無いノードを並べて評価し、整定後に同じ形へ戻ることまで比べる（出力が有限なだけでは、ポーズに固まっていても通ってしまうため）。
namespace KawaiiPhysicsNonFiniteRecoveryTestPrivate
{
	using namespace KawaiiPhysicsNodeFixture;

	const double GNaN = std::numeric_limits<double>::quiet_NaN();
	const double GInf = std::numeric_limits<double>::infinity();
	const TCHAR* const GRecoveryWarning = TEXT("NaN or Inf got into the simulation");

	constexpr int32 GInjectFrame = 30;
	constexpr int32 GSettleFrames = 600;
	constexpr int32 GChains = 3;
	constexpr int32 GBonesPerChain = 4;

	struct FMode
	{
		EKawaiiPhysicsSimulationSpace Space = EKawaiiPhysicsSimulationSpace::ComponentSpace;
		bool bFixedSubstepping = true;
		// ボーン拘束と、末端・ボーン間・拘束間のダミーを使う
		bool bConstraintsAndDummies = false;

		FString ToString() const
		{
			return FString::Printf(TEXT("%s/%s%s"), *UEnum::GetValueAsString(Space),
				bFixedSubstepping ? TEXT("Fixed") : TEXT("Legacy"),
				bConstraintsAndDummies ? TEXT("/ConstraintsAndDummies") : TEXT(""));
		}
	};

	TArray<FMode> MakeAllModes()
	{
		TArray<FMode> Modes;
		for (const EKawaiiPhysicsSimulationSpace Space : {EKawaiiPhysicsSimulationSpace::ComponentSpace,
			EKawaiiPhysicsSimulationSpace::WorldSpace, EKawaiiPhysicsSimulationSpace::BaseBoneSpace})
		{
			for (const bool bFixed : {true, false})
			{
				for (const bool bExtras : {false, true})
				{
					Modes.Add({Space, bFixed, bExtras});
				}
			}
		}
		return Modes;
	}

	FOptions MakeOptions(const FMode& Mode)
	{
		FOptions Options;
		Options.Bones = BuildHair(GChains, GBonesPerChain);
		Options.SimulationSpace = Mode.Space;
		if (Mode.Space == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
		{
			Options.BaseBoneName = TEXT("hair_root");
		}
		Options.ConfigureDeveloperSettings = [Mode](UKawaiiPhysicsDeveloperSettings& Settings)
		{
			Settings.bUseFixedSubstepping = Mode.bFixedSubstepping;
		};
		Options.ConfigureNode = [Mode](FAnimNode_KawaiiPhysics& Node)
		{
			Node.RootBone.BoneName = TEXT("hair_root");
			Node.bAllowWorldCollision = false;
			// ポーズ（真下）と違う向きへ引き、復帰後に動き直しているかを位置で見分けられるようにする
			Node.Gravity = FVector(980.0, 0.0, 0.0);
			if (Mode.bConstraintsAndDummies)
			{
				Node.DummyBoneLength = 3.0f;
				Node.BoneSubdivisionCount = 1;
				Node.BoneConstraintSubdivisionCount = 1;
				for (int32 Chain = 0; Chain + 1 < GChains; ++Chain)
				{
					FModifyBoneConstraint& Constraint = Node.BoneConstraints.AddDefaulted_GetRef();
					Constraint.Bone1.BoneName = GetHairBoneName(Chain, 2);
					Constraint.Bone2.BoneName = GetHairBoneName(Chain + 1, 2);
				}
			}
		};
		return Options;
	}

	bool IsOutputFinite(const FFixture& Fixture)
	{
		return !Fixture.OutTransforms.ContainsByPredicate([](const FBoneTransform& Bone)
		{
			return Bone.Transform.ContainsNaN();
		});
	}

	bool IsStateFinite(const FAnimNode_KawaiiPhysics& Node)
	{
		return !Node.ModifyBones.ContainsByPredicate([](const FKawaiiPhysicsModifyBone& Bone)
		{
			return Bone.Location.ContainsNaN() || Bone.PrevLocation.ContainsNaN() || Bone.PoseLocation.ContainsNaN() ||
				Bone.OutputLocation.ContainsNaN();
		});
	}

	double MaxOutputDistance(const FFixture& A, const FFixture& B)
	{
		if (A.OutTransforms.IsEmpty() || A.OutTransforms.Num() != B.OutTransforms.Num())
		{
			return GInf;
		}
		double Max = 0.0;
		for (int32 Index = 0; Index < A.OutTransforms.Num(); ++Index)
		{
			Max = FMath::Max(Max, FVector::Dist(A.OutTransforms[Index].Transform.GetLocation(),
				B.OutTransforms[Index].Transform.GetLocation()));
		}
		return Max;
	}

	double MaxDistanceFromPose(const FAnimNode_KawaiiPhysics& Node)
	{
		double Max = 0.0;
		for (const FKawaiiPhysicsModifyBone& Bone : Node.ModifyBones)
		{
			if (!Bone.bBridgeDummy)
			{
				Max = FMath::Max(Max, FVector::Dist(Bone.OutputLocation, Bone.PoseLocation));
			}
		}
		return Max;
	}

	// Inject(Node, true) で不正値を入れ、Inject(Node, false) で元へ戻す。
	// 入力ポーズは常に有限なので、不正値のフレームも含めて出力は有限でなければならない。
	bool RunRecovery(FAutomationTestBase& Test, const FString& Label, const FOptions& Options,
		TFunctionRef<void(FAnimNode_KawaiiPhysics&, bool)> Inject, const int32 InjectFrame = GInjectFrame,
		const FOptions* ControlOptions = nullptr)
	{
		FFixture Fixture(Options);
		FFixture Control(ControlOptions ? *ControlOptions : Options);
		int32 NonFiniteOutputFrames = 0;
		int32 LastNonFiniteStateFrame = INDEX_NONE;
		for (int32 Frame = 0; Frame <= InjectFrame + GSettleFrames; ++Frame)
		{
			if (Frame == InjectFrame)
			{
				Inject(Fixture.Node, true);
			}
			Fixture.EvaluateFrame(Frame);
			Control.EvaluateFrame(Frame);
			if (Frame == InjectFrame)
			{
				Inject(Fixture.Node, false);
			}
			if (!IsOutputFinite(Fixture))
			{
				++NonFiniteOutputFrames;
			}
			if (!IsStateFinite(Fixture.Node))
			{
				LastNonFiniteStateFrame = Frame;
			}
		}

		const double Distance = MaxOutputDistance(Fixture, Control);
		const double Moved = MaxDistanceFromPose(Control.Node);
		bool bOk = Test.TestEqual(Label + TEXT(": frames with a non-finite output"), NonFiniteOutputFrames, 0);
		bOk &= Test.TestTrue(FString::Printf(TEXT("%s: state is finite after the bad frame (last bad frame %d)"), *Label,
			LastNonFiniteStateFrame), LastNonFiniteStateFrame <= InjectFrame);
		bOk &= Test.TestTrue(FString::Printf(TEXT("%s: the undisturbed run leaves the pose (%.3f cm)"), *Label, Moved),
			Moved > 1.0);
		bOk &= Test.TestTrue(FString::Printf(TEXT("%s: settles where the undisturbed run does (%.5f cm apart)"), *Label,
			Distance), Distance < 0.01);
		return bOk;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsNonFiniteForceRecoveryTest,
	"KawaiiPhysics.Runtime.NonFiniteRecovery.Force",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsNonFiniteForceRecoveryTest::RunTest(const FString& Parameters)
{
	using namespace KawaiiPhysicsNonFiniteRecoveryTestPrivate;

	AddExpectedError(GRecoveryWarning, EAutomationExpectedErrorFlags::Contains, 0);

	bool bOk = true;
	for (const FMode& Mode : MakeAllModes())
	{
		for (const double Value : {GNaN, GInf, -GInf})
		{
			bOk &= RunRecovery(*this, FString::Printf(TEXT("%s force=%f"), *Mode.ToString(), Value), MakeOptions(Mode),
				[Value](FAnimNode_KawaiiPhysics& Node, const bool bInject)
				{
					Node.SimpleExternalForce = bInject ? FVector(Value, 0.0, 0.0) : FVector::ZeroVector;
				});
		}
	}
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsNonFiniteComponentRecoveryTest,
	"KawaiiPhysics.Runtime.NonFiniteRecovery.ComponentTransform",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsNonFiniteComponentRecoveryTest::RunTest(const FString& Parameters)
{
	using namespace KawaiiPhysicsNonFiniteRecoveryTestPrivate;

	AddExpectedError(GRecoveryWarning, EAutomationExpectedErrorFlags::Contains, 0);

	// 入力ポーズ自体の NaN はエンジンの check（BonePose.h）で止まるため、エディタのテストでは入れられない。
	// WorldSpace では Component の変換から各ボーンのポーズが NaN になるので、ポーズが壊れた経路もここで通る。
	bool bOk = true;
	for (const FMode& Mode : MakeAllModes())
	{
		// 0 フレーム目は、壊れた変換でボーン・拘束長・ダミーを作ってしまう場合。
		// 144fps は、ステップが走らないフレームと、消費しきれず次へ繰り越す移動がある場合
		for (const int32 BadFrame : {0, GInjectFrame, GInjectFrame + 1})
		{
			for (const float FrameDt : {1.0f / 60.0f, 1.0f / 144.0f})
			{
				const auto MakeComponentOptions = [&Mode, FrameDt](const int32 InBadFrame)
				{
					FOptions Options = MakeOptions(Mode);
					Options.FrameDt = FrameDt;
					Options.SetComponentTransform = [InBadFrame](USkeletalMeshComponent& Component, const int32 Frame)
					{
						// SetWorldTransform は NaN を ensure で弾くため、直接書き込む
						Component.SetComponentToWorld(FTransform(FVector(Frame == InBadFrame ? GNaN : 100.0, 0.0, 0.0)));
					};
					return Options;
				};
				const FOptions Control = MakeComponentOptions(INDEX_NONE);
				bOk &= RunRecovery(*this, FString::Printf(TEXT("%s component frame=%d dt=%.4f"), *Mode.ToString(),
					BadFrame, FrameDt), MakeComponentOptions(BadFrame), [](FAnimNode_KawaiiPhysics&, bool) {}, BadFrame, &Control);
			}
		}
	}
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsNonFiniteSettingsRecoveryTest,
	"KawaiiPhysics.Runtime.NonFiniteRecovery.SyncBoneAndCurveForce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsNonFiniteSettingsRecoveryTest::RunTest(const FString& Parameters)
{
	using namespace KawaiiPhysicsNonFiniteRecoveryTestPrivate;

	const float NaN = std::numeric_limits<float>::quiet_NaN();
	bool bOk = true;
	for (const bool bFixed : {true, false})
	{
		const FMode Mode{EKawaiiPhysicsSimulationSpace::ComponentSpace, bFixed, false};

		// SyncBone はポーズへ直接足すので、不正値のフレームでもポーズが有限でなければならない（復帰の警告も出ない）
		FOptions SyncOptions = MakeOptions(Mode);
		const TFunction<void(FAnimNode_KawaiiPhysics&)> ConfigureBase = SyncOptions.ConfigureNode;
		SyncOptions.ConfigureNode = [ConfigureBase](FAnimNode_KawaiiPhysics& Node)
		{
			ConfigureBase(Node);
			FKawaiiPhysicsSyncBone& SyncBone = Node.SyncBones.AddDefaulted_GetRef();
			SyncBone.Bone.BoneName = TEXT("hair_root");
			SyncBone.TargetRoots.AddDefaulted_GetRef().Bone.BoneName = GetHairBoneName(0, 0);
		};
		SyncOptions.SetInputPose = [](FCompactPose& Pose, int32)
		{
			Pose[FCompactPoseBoneIndex(0)].SetTranslation(FVector(5.0, 0.0, 0.0));
		};
		bOk &= RunRecovery(*this, Mode.ToString() + TEXT(" SyncBone"), SyncOptions,
			[NaN](FAnimNode_KawaiiPhysics& Node, const bool bInject)
			{
				Node.SyncBones[0].GlobalScale = bInject ? FVector(NaN) : FVector::OneVector;
			});

		// カーブ外力の時刻は加算で進むため、TimeScale が一度 NaN になるとカーブが止まったままになり得る
		FOptions CurveOptions = MakeOptions(Mode);
		CurveOptions.ConfigureNode = [ConfigureBase](FAnimNode_KawaiiPhysics& Node)
		{
			ConfigureBase(Node);
			FKawaiiPhysics_ExternalForce_Curve& Force = AddExternalForce<FKawaiiPhysics_ExternalForce_Curve>(Node);
			Force.RandomForceScaleRange = FFloatInterval(1.0f, 1.0f);
			Force.ForceCurve.GetRichCurve(2)->AddKey(0.0f, -200.0f);
			Force.ForceCurve.GetRichCurve(2)->AddKey(1.0f, 200.0f);
		};
		FFixture Fixture(CurveOptions);
		FBox TipRange(ForceInit);
		for (int32 Frame = 0; Frame < 300; ++Frame)
		{
			Fixture.Node.ExternalForces[0].GetMutable<FKawaiiPhysics_ExternalForce_Curve>().TimeScale =
				Frame == GInjectFrame ? NaN : 1.0f;
			Fixture.EvaluateFrame();
			bOk &= TestTrue(FString::Printf(TEXT("%s Curve frame %d: output is finite"), *Mode.ToString(), Frame),
				IsOutputFinite(Fixture));
			if (Frame >= 180)
			{
				TipRange += Fixture.OutTransforms.Last().Transform.GetLocation();
			}
		}
		bOk &= TestTrue(FString::Printf(TEXT("%s Curve: the force keeps following the curve (tip moves %.3f cm)"),
			*Mode.ToString(), TipRange.GetSize().GetMax()), TipRange.GetSize().GetMax() > 1.0);
	}
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsNonFiniteWorldCollisionTest,
	"KawaiiPhysics.Runtime.NonFiniteRecovery.WorldCollision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsNonFiniteWorldCollisionTest::RunTest(const FString& Parameters)
{
	using namespace KawaiiPhysicsNonFiniteRecoveryTestPrivate;

	AddExpectedError(GRecoveryWarning, EAutomationExpectedErrorFlags::Contains, 1);

	// 非有限な sweep は物理側の ensure に掛かるので、起きればこのテストが失敗する
	FOptions Options = MakeOptions(FMode{});
	const TFunction<void(FAnimNode_KawaiiPhysics&)> ConfigureBase = Options.ConfigureNode;
	Options.ConfigureNode = [ConfigureBase](FAnimNode_KawaiiPhysics& Node)
	{
		ConfigureBase(Node);
		Node.bAllowWorldCollision = true;
		Node.PhysicsSettings.Radius = 1.0f;
	};
	FFixture Fixture(Options);
	Fixture.World->CreatePhysicsScene();

	// 不正値が続いても警告は 1 回だけで、出力は有限のまま
	bool bOk = true;
	for (int32 Frame = 0; Frame < 60; ++Frame)
	{
		const bool bInject = Frame >= 20 && Frame < 30;
		Fixture.Node.SimpleExternalForce = bInject ? FVector(GNaN) : FVector::ZeroVector;
		Fixture.EvaluateFrame();
		bOk &= TestTrue(FString::Printf(TEXT("frame %d: output and state are finite"), Frame),
			IsOutputFinite(Fixture) && IsStateFinite(Fixture.Node));
	}
	bOk &= TestTrue(TEXT("simulates again after the bad frames"), MaxDistanceFromPose(Fixture.Node) > 1.0);
	return bOk;
}

#endif
