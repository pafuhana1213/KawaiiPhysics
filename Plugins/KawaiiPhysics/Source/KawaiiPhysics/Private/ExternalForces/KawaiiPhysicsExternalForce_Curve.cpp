// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#include "ExternalForces/KawaiiPhysicsExternalForce_Curve.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(KawaiiPhysicsExternalForce_Curve)

DECLARE_CYCLE_STAT(TEXT("KawaiiPhysics_ExternalForce_Curve_Apply"), STAT_KawaiiPhysics_ExternalForce_Curve_Apply,
                   STATGROUP_Anim);

void FKawaiiPhysics_ExternalForce_Curve::InitMaxCurveTime()
{
	// 前回の値を引き継がない（カーブを短くした場合や、初期化し直した場合に古い長さが残らないように）
	MaxCurveTime = 0.0f;
	if (const FRichCurve* CurveX = ForceCurve.GetRichCurve(0); CurveX && !CurveX->IsEmpty())
	{
		MaxCurveTime = FMath::Max(MaxCurveTime, CurveX->GetLastKey().Time);
	}
	if (const FRichCurve* CurveY = ForceCurve.GetRichCurve(1); CurveY && !CurveY->IsEmpty())
	{
		MaxCurveTime = FMath::Max(MaxCurveTime, CurveY->GetLastKey().Time);
	}
	if (const FRichCurve* CurveZ = ForceCurve.GetRichCurve(2); CurveZ && !CurveZ->IsEmpty())
	{
		MaxCurveTime = FMath::Max(MaxCurveTime, CurveZ->GetLastKey().Time);
	}
}

void FKawaiiPhysics_ExternalForce_Curve::Initialize(const FAnimationInitializeContext& Context)
{
	FKawaiiPhysics_ExternalForce::Initialize(Context);

	InitMaxCurveTime();
}

void FKawaiiPhysics_ExternalForce_Curve::PreApply(FAnimNode_KawaiiPhysics& Node,
                                                  FComponentSpacePoseContext& PoseContext)
{
	Super::PreApply(Node, PoseContext);

#if WITH_EDITOR
	InitMaxCurveTime();
#endif

	// 非有限な TimeScale が一度でも入ると Time は足し算では戻らないため、先頭からやり直す
	if (!FMath::IsFinite(Time))
	{
		Time = 0.0f;
	}
	PrevTime = Time;

	if (CurveEvaluateType == EExternalForceCurveEvaluateType::Single)
	{
		Time += Node.GetStepDeltaTime() * TimeScale;
		if (MaxCurveTime > 0 && Time > MaxCurveTime)
		{
			Time = FMath::Fmod(Time, MaxCurveTime);
		}
		Force = ForceCurve.GetValue(Time) * RandomizedForceScale;
	}
	else
	{
		TArray<FVector> CurveValues;
		// SubstepCountが0以下でもゼロ除算しないよう最低1にクランプ
		const int32 Steps = FMath::Max(SubstepCount, 1);
		const float SubStep = Node.GetStepDeltaTime() * TimeScale / Steps;

		for (int i = 0; i < Steps; ++i)
		{
			Time += SubStep;
			if (MaxCurveTime > 0 && Time > MaxCurveTime)
			{
				Time = FMath::Fmod(Time, MaxCurveTime);
			}
			CurveValues.Add(ForceCurve.GetValue(Time));
		}

		Force = FVector::ZeroVector;
		switch (CurveEvaluateType)
		{
		case EExternalForceCurveEvaluateType::Average:
			for (const auto& CurveValue : CurveValues)
			{
				Force += CurveValue;
			}
			Force /= static_cast<float>(Steps);

			break;

		case EExternalForceCurveEvaluateType::Max:
			Force = FVector(TNumericLimits<float>::Lowest());
			for (const auto& CurveValue : CurveValues)
			{
				Force = FVector::Max(Force, CurveValue);
			}
			break;
		case EExternalForceCurveEvaluateType::Min:
			Force = FVector(FLT_MAX);
			for (const auto& CurveValue : CurveValues)
			{
				Force = FVector::Min(Force, CurveValue);
			}
			break;
		default:
			break;
		}

		Force *= RandomizedForceScale;
	}

	// BoneSpace はボーンローカルの生ベクトルをキャッシュし、Apply 側で BoneTM を1回だけ掛ける
	ForceInComponentSpace = ConvertExternalForceToComponentSpace(Node, PoseContext, Force);
	Force = ConvertExternalForceToSimulationSpace(Node, PoseContext, Force);
	ForceInSimSpaceAtPreApply = Force;
	ForcePreApplySerial = Node.GetExternalForcePreApplySerial();
}

void FKawaiiPhysics_ExternalForce_Curve::Apply(FKawaiiPhysicsModifyBone& Bone, FAnimNode_KawaiiPhysics& Node,
                                               FComponentSpacePoseContext& PoseContext, const FTransform& BoneTM)
{
	if (!CanApply(Bone))
	{
		return;
	}

	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_ExternalForce_Curve_Apply);

	float ForceRate = 1.0f;
	if (const auto Curve = ForceRateByBoneLengthRate.GetRichCurve(); !Curve->IsEmpty())
	{
		ForceRate = Curve->Eval(Bone.LengthRateFromRoot);
	}

	if (ExternalForceSpace == EExternalForceSpace::BoneSpace)
	{
		const FVector BoneForce = BoneTM.TransformVector(Force);
		Bone.Location += BoneForce * ForceRate * Node.GetStepDeltaTime();

#if ENABLE_ANIM_DEBUG
		BoneForceMap.Add(GetBoneForceKey(Bone), BoneForce * ForceRate);
#endif
	}
	else
	{
		// この評価で未準備、または派生が Force を置き換えた場合は、従来の sim 空間の値を使う。
		const FVector StepForce = Node.IsUsingBaseBoneStepTransforms() && ForcePreApplySerial == Node.GetExternalForcePreApplySerial()
			&& FMemory::Memcmp(&Force, &ForceInSimSpaceAtPreApply, sizeof(FVector)) == 0
			? Node.ConvertComponentVectorToSimulationSpace(PoseContext, ForceInComponentSpace) : Force;
		Bone.Location += StepForce * ForceRate * Node.GetStepDeltaTime();

#if ENABLE_ANIM_DEBUG
		BoneForceMap.Add(GetBoneForceKey(Bone), StepForce * ForceRate);
#endif
	}
}
