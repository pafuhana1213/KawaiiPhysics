// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#include "AnimNode_KawaiiPhysics.h"

#include "AnimationRuntime.h"
#include "KawaiiPhysicsAngleLimit.h"
#include "KawaiiPhysicsBoneConstraintsDataAsset.h"
#include "KawaiiPhysicsCustomExternalForce.h"
#include "KawaiiPhysicsDeveloperSettings.h"
#include "ExternalForces/KawaiiPhysicsExternalForce.h"
#include "KawaiiPhysicsExternalForcePostApply.h"
#include "ExternalForces/KawaiiPhysicsExternalForce_ProceduralWind.h"
#include "ExternalForces/KawaiiPhysicsExternalForce_Wind.h"
#include "KawaiiPhysicsLimitsDataAsset.h"
#include "KawaiiPhysicsNodeWarning.h"
#include "KawaiiPhysicsSharedCollisionSubsystem.h"
#include "Animation/AnimInstanceProxy.h"
#include "Curves/CurveFloat.h"
#include "Runtime/Launch/Resources/Version.h"
#include "SceneInterface.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Engine/World.h"
#include "PhysicsEngine/PhysicsSettings.h"

#if !UE_VERSION_OLDER_THAN(5, 5, 0)
#include "PhysicsEngine/SkeletalBodySetup.h"
#endif

#if !UE_VERSION_OLDER_THAN(5, 6, 0)
#include "Animation/AnimInstance.h"
#endif

#if WITH_EDITOR
#include "UnrealEdGlobals.h"
#include "Editor/UnrealEdEngine.h"
#endif

#include "KawaiiPhysics.h"
#include "AnimNode_KawaiiPhysicsInternal.h"

// SimpleWorldCollision CVar（AnimNode_KawaiiPhysics.cpp で定義）
extern TAutoConsoleVariable<int32> CVarSimpleWorldCollisionEnable;

namespace AnimNodeKawaiiPhysicsSimulationPrivate
{
	constexpr float TransientGustLifetimeMargin = 0.2f;

	// InstancedStructがProceduralWindであれば可変ポインタを返す（型不一致・無効ならnullptr）
	static FKawaiiPhysics_ExternalForce_ProceduralWind* GetMutableProceduralWindInNode(FInstancedStruct& InstancedStruct)
	{
		if (!InstancedStruct.IsValid() ||
			InstancedStruct.GetScriptStruct() != FKawaiiPhysics_ExternalForce_ProceduralWind::StaticStruct())
		{
			return nullptr;
		}

		return InstancedStruct.GetMutablePtr<FKawaiiPhysics_ExternalForce_ProceduralWind>();
	}

	// 時計が前回の時刻より戻ったか。float の丸めによる微小な戻り（時刻が大きいほど粗い）は戻りとみなさない
	static bool IsClockRewound(const float PrevTime, const float CurrentTime)
	{
		return CurrentTime < PrevTime - FMath::Max(KINDA_SMALL_NUMBER, FMath::Abs(PrevTime) * 1.0e-6f);
	}

	// 一時突風の時計を、元の時計の 1 フレーム前に合わせる（突風の最初のサンプルを、通常と同じく開始から 1 フレーム後にする）
	static void ResetTransientGustClockToSource(FKawaiiProceduralWindRuntimeState& State,
	                                            const FKawaiiPhysics_ExternalForce_ProceduralWind& Source,
	                                            const float DeltaTime)
	{
		const FKawaiiProceduralWindRuntimeState& SourceState = *Source.RuntimeState;
		const float Dt = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.0f) : 0.0f;
		const float TimeStep = Dt * (SourceState.SharedPublisherEntry.IsValid()
			                             ? SourceState.CachedPublisherTimeScale : Source.TimeScale);
		State.Time = FMath::IsFinite(TimeStep) ? SourceState.Time - TimeStep : SourceState.Time;
		State.UnscaledTime = SourceState.UnscaledTime - Dt;
	}

	// worker上で突風用ProceduralWindを構築する
	static void BuildTransientGustForceFromSource(FAnimNode_KawaiiPhysics& Node,
	                                       const FKawaiiPhysicsTransientGustRequest& Request,
	                                       FKawaiiPhysics_ExternalForce_ProceduralWind* Source)
	{
		if (!FMath::IsFinite(Request.Strength) || !FMath::IsFinite(Request.RiseTime) ||
			!FMath::IsFinite(Request.HoldTime) || !FMath::IsFinite(Request.DecayTime)) { return; }
		FKawaiiPhysicsTransientExternalForce& Entry = Node.TransientForceStore.Items.AddDefaulted_GetRef();
		Entry.Force = FInstancedStruct::Make<FKawaiiPhysics_ExternalForce_ProceduralWind>();
		Entry.HandleId = Request.HandleId;
		Entry.bIsTransientGust = true;
		if (Source)
		{
			for (int32 Index = 0; Index < Node.ExternalForces.Num(); ++Index)
			{
				if (GetMutableProceduralWindInNode(Node.ExternalForces[Index]) == Source)
				{
					Entry.SourceForceIndex = Index;
					Entry.SourceWind = Source;
					break;
				}
			}
		}

		FKawaiiPhysics_ExternalForce_ProceduralWind* Wind =
			Entry.Force.GetMutablePtr<FKawaiiPhysics_ExternalForce_ProceduralWind>();
		if (!Wind)
		{
			Node.TransientForceStore.Items.Pop();
			return;
		}

		if (Source)
		{
			Wind->ApplyBoneFilter = Source->ApplyBoneFilter;
			Wind->IgnoreBoneFilter = Source->IgnoreBoneFilter;
			Wind->ForceRateByBoneLengthRate = Source->ForceRateByBoneLengthRate;
			Wind->RandomForceScaleRange = Source->RandomForceScaleRange;
			Wind->TimeScale = Source->TimeScale;
		}

		// 明示方向は決定論的なバーストとしてノイズ無し、方向継承時は旧挙動（authored のノイズ入り方向）に合わせて揺らぎも継承する。
		if (!Request.Direction.IsNearlyZero(KINDA_SMALL_NUMBER))
		{
			Wind->ExternalForceSpace = EExternalForceSpace::WorldSpace;
			Wind->WindDirection = Request.Direction;
		}
		else if (Source)
		{
			Wind->ExternalForceSpace = Source->ExternalForceSpace;
			Wind->WindDirection = Source->WindDirection;
			Wind->WindDirectionNoiseAngle = Source->WindDirectionNoiseAngle;
			Wind->WindDirectionNoisePeriod = Source->WindDirectionNoisePeriod;
			Wind->Seed = Source->Seed;
		}

		Entry.RemainingLifetime = TransientGustLifetimeMargin;
		if (Source && Source->RuntimeState.IsValid())
		{
			Entry.SourceTimeAtRequest = Source->RuntimeState->Time;
			Entry.SourceUnscaledTimeAtRequest = Source->RuntimeState->UnscaledTime;
		}

		// RequestGust後にProceduralWind本体をコピーするとRuntimeState内のPendingGustが失われる。
		// Shared のコピーは Local に戻す（Entry へ転送すると全消費者に飛ぶ）。
		Wind->RequestLocalGust(Request.Strength, Request.RiseTime, Request.DecayTime, Request.HoldTime,
			Request.bRealTimeEnvelope);
	}

	// worker上で突風用ProceduralWindを構築する
	static void BuildTransientGustForce(FAnimNode_KawaiiPhysics& Node, const FKawaiiPhysicsTransientGustRequest& Request)
	{
		if (Request.InheritForceIndex == FAnimNode_KawaiiPhysics::TransientGustInheritAllWinds)
		{
			// Component API 用: authored wind ごとの旧挙動＝各 wind のフィルタ/空間/方向で突風、を transient で再現する
			TArray<FKawaiiPhysics_ExternalForce_ProceduralWind*> Sources;
			for (int32 i = 0; i < Node.ExternalForces.Num(); ++i)
			{
				FKawaiiPhysics_ExternalForce_ProceduralWind* Candidate =
					GetMutableProceduralWindInNode(Node.ExternalForces[i]);
				if (Candidate && Candidate->bIsEnabled)
				{
					Sources.Add(Candidate);
				}
			}

			if (Sources.IsEmpty())
			{
				BuildTransientGustForceFromSource(Node, Request, nullptr);
				return;
			}

			for (FKawaiiPhysics_ExternalForce_ProceduralWind* Source : Sources)
			{
				BuildTransientGustForceFromSource(Node, Request, Source);
			}
			return;
		}

		FKawaiiPhysics_ExternalForce_ProceduralWind* Source = nullptr;
		if (Node.ExternalForces.IsValidIndex(Request.InheritForceIndex))
		{
			Source = GetMutableProceduralWindInNode(Node.ExternalForces[Request.InheritForceIndex]);
		}

		if (!Source)
		{
			for (int32 i = 0; i < Node.ExternalForces.Num(); ++i)
			{
				FKawaiiPhysics_ExternalForce_ProceduralWind* Candidate =
					GetMutableProceduralWindInNode(Node.ExternalForces[i]);
				if (Candidate && Candidate->bIsEnabled)
				{
					Source = Candidate;
					break;
				}
			}
		}

		BuildTransientGustForceFromSource(Node, Request, Source);
	}
} // namespace AnimNodeKawaiiPhysicsSimulationPrivate

FKawaiiPhysicsSettingsMultiplier FAnimNode_KawaiiPhysics::ComputeEffectivePhysicsSettingsMultiplierScale() const
{
	FKawaiiPhysicsSettingsMultiplier Effective;

	for (const FKawaiiPhysicsActiveSettingsMultiplier& Item : TransientForceStore.SettingsMultiplierItems)
	{
		float EnvelopeAlpha = 0.0f;
		if (Item.bExternallyDriven)
		{
			EnvelopeAlpha = Item.DrivenAlpha;
		}
		else if (Item.bInfiniteHold)
		{
			const float RiseAlpha = Item.RiseTime > 0.0f
				                        ? FMath::Clamp(Item.ElapsedTime / Item.RiseTime, 0.0f, 1.0f)
				                        : 1.0f;
			EnvelopeAlpha = Item.PeakAlpha * RiseAlpha;
		}
		else
		{
			EnvelopeAlpha = Item.PeakAlpha * KawaiiPhysics::EvaluateEnvelopeAlpha01(
				Item.RiseTime, Item.HoldTime, Item.DecayTime, Item.ElapsedTime);
		}

		Effective.Damping *= FMath::Lerp(1.0f, Item.Scale.Damping, EnvelopeAlpha);
		Effective.Stiffness *= FMath::Lerp(1.0f, Item.Scale.Stiffness, EnvelopeAlpha);
		Effective.WorldDampingLocation *= FMath::Lerp(1.0f, Item.Scale.WorldDampingLocation, EnvelopeAlpha);
		Effective.WorldDampingRotation *= FMath::Lerp(1.0f, Item.Scale.WorldDampingRotation, EnvelopeAlpha);
		Effective.Radius *= FMath::Lerp(1.0f, Item.Scale.Radius, EnvelopeAlpha);
		Effective.LimitAngle *= FMath::Lerp(1.0f, Item.Scale.LimitAngle, EnvelopeAlpha);
	}

	return Effective;
}

void FAnimNode_KawaiiPhysics::UpdatePhysicsSettingsOfModifyBones()
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_UpdatePhysicsSetting);

	// αはボーンに依存しないためループ前に1回だけ解決する
	const FKawaiiPhysicsSettingsMultiplier OverrideScale = ComputeEffectivePhysicsSettingsMultiplierScale();

	const FRichCurve* DampingCurve = DampingCurveData.GetRichCurveConst();
	const FRichCurve* WorldDampingLocationCurve = WorldDampingLocationCurveData.GetRichCurveConst();
	const FRichCurve* WorldDampingRotationCurve = WorldDampingRotationCurveData.GetRichCurveConst();
	const FRichCurve* StiffnessCurve = StiffnessCurveData.GetRichCurveConst();
	const FRichCurve* RadiusCurve = RadiusCurveData.GetRichCurveConst();
	const FRichCurve* LimitAngleCurve = LimitAngleCurveData.GetRichCurveConst();
	const bool bPerAxisLimitAngle = PhysicsSettings.LimitAngleMode == EKawaiiPhysicsLimitAngleMode::PerAxis;

	if (DampingCurve->IsEmpty() && WorldDampingLocationCurve->IsEmpty() && WorldDampingRotationCurve->IsEmpty() &&
		StiffnessCurve->IsEmpty() && RadiusCurve->IsEmpty() && LimitAngleCurve->IsEmpty())
	{
		// 全カーブが空なら Eval は時刻非依存のため、フレーム内で1回だけ評価する
		const float DampingCurveScale = DampingCurve->Eval(0.0f, 1.0f);
		const float WorldDampingLocationCurveScale = WorldDampingLocationCurve->Eval(0.0f, 1.0f);
		const float WorldDampingRotationCurveScale = WorldDampingRotationCurve->Eval(0.0f, 1.0f);
		const float StiffnessCurveScale = StiffnessCurve->Eval(0.0f, 1.0f);
		const float RadiusCurveScale = RadiusCurve->Eval(0.0f, 1.0f);
		const float LimitAngleCurveScale = LimitAngleCurve->Eval(0.0f, 1.0f);

		const float Damping = FMath::Clamp(
			PhysicsSettings.Damping * DampingCurveScale * OverrideScale.Damping, 0.0f, 1.0f);
		const float WorldDampingLocation = FMath::Clamp(
			PhysicsSettings.WorldDampingLocation * WorldDampingLocationCurveScale * OverrideScale.WorldDampingLocation,
			0.0f, 1.0f);
		const float WorldDampingRotation = FMath::Clamp(
			PhysicsSettings.WorldDampingRotation * WorldDampingRotationCurveScale * OverrideScale.WorldDampingRotation,
			0.0f, 1.0f);
		const float Stiffness = FMath::Clamp(
			PhysicsSettings.Stiffness * StiffnessCurveScale * OverrideScale.Stiffness, 0.0f, 1.0f);
		const float Radius = FMath::Max(
			PhysicsSettings.Radius * RadiusCurveScale * OverrideScale.Radius, 0.0f);
		const float BaseLimitAngle = FMath::Max(
			PhysicsSettings.LimitAngle * LimitAngleCurveScale, 0.0f);
		const float LimitAngle = BaseLimitAngle > 0.0f
			                         ? FMath::Max(BaseLimitAngle * OverrideScale.LimitAngle, KINDA_SMALL_NUMBER)
			                         : 0.0f;
		const FKawaiiPhysicsPerAxisLimitAngle PerAxisLimitAngle = bPerAxisLimitAngle
			? KawaiiPhysics::AngleLimit::ScalePerAxisLimitAngle(
				PhysicsSettings.PerAxisLimitAngle, LimitAngleCurveScale * OverrideScale.LimitAngle)
			: FKawaiiPhysicsPerAxisLimitAngle();

		for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			Bone.PhysicsSettings.Damping = Damping;
			Bone.PhysicsSettings.WorldDampingLocation = WorldDampingLocation;
			Bone.PhysicsSettings.WorldDampingRotation = WorldDampingRotation;
			Bone.PhysicsSettings.Stiffness = Stiffness;
			Bone.PhysicsSettings.Radius = Radius;
			Bone.PhysicsSettings.LimitAngle = LimitAngle;
			Bone.PhysicsSettings.LimitAngleMode = PhysicsSettings.LimitAngleMode;
			Bone.PhysicsSettings.PerAxisLimitAngle = PerAxisLimitAngle;
		}

		return;
	}

	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		const float LengthRate = Bone.LengthRateFromRoot;

		// Damping
		Bone.PhysicsSettings.Damping = FMath::Clamp(
			PhysicsSettings.Damping * DampingCurve->Eval(
				LengthRate, 1.0f) * OverrideScale.Damping, 0.0f, 1.0f);

		// WorldLocationDamping
		Bone.PhysicsSettings.WorldDampingLocation = FMath::Clamp(
			PhysicsSettings.WorldDampingLocation * WorldDampingLocationCurve->Eval(
				LengthRate, 1.0f) * OverrideScale.WorldDampingLocation, 0.0f, 1.0f);

		// WorldRotationDamping
		Bone.PhysicsSettings.WorldDampingRotation = FMath::Clamp(
			PhysicsSettings.WorldDampingRotation * WorldDampingRotationCurve->Eval(
				LengthRate, 1.0f) * OverrideScale.WorldDampingRotation, 0.0f, 1.0f);

		// Stiffness
		Bone.PhysicsSettings.Stiffness = FMath::Clamp(
			PhysicsSettings.Stiffness * StiffnessCurve->Eval(
				LengthRate, 1.0f) * OverrideScale.Stiffness, 0.0f, 1.0f);

		// Radius
		Bone.PhysicsSettings.Radius = FMath::Max(
			PhysicsSettings.Radius * RadiusCurve->Eval(
				LengthRate, 1.0f) * OverrideScale.Radius, 0.0f);

		// LimitAngle
		const float LimitAngleCurveScale = LimitAngleCurve->Eval(LengthRate, 1.0f);
		const float BaseLimitAngle = FMath::Max(PhysicsSettings.LimitAngle * LimitAngleCurveScale, 0.0f);
		// LimitAngle==0 は「制限なし」を意味するため、制限ありのボーンが倍率で0へ落ちて反転しないよう極小値で止める
		Bone.PhysicsSettings.LimitAngle = BaseLimitAngle > 0.0f
			                                  ? FMath::Max(BaseLimitAngle * OverrideScale.LimitAngle,
			                                               KINDA_SMALL_NUMBER)
			                                  : 0.0f;

		// PerAxis の 0 はロックを意味するため、円錐のような下限クランプは不要
		Bone.PhysicsSettings.LimitAngleMode = PhysicsSettings.LimitAngleMode;
		if (bPerAxisLimitAngle)
		{
			Bone.PhysicsSettings.PerAxisLimitAngle = KawaiiPhysics::AngleLimit::ScalePerAxisLimitAngle(
				PhysicsSettings.PerAxisLimitAngle, LimitAngleCurveScale * OverrideScale.LimitAngle);
		}
	}
}

void FAnimNode_KawaiiPhysics::ConsumeAndRemoveExpiredTransientExternalForces(const float InFrameDeltaTime)
{
	for (int32 i = TransientForceStore.Items.Num() - 1; i >= 0; --i)
	{
		auto& Item = TransientForceStore.Items[i];
		if (Item.bIsTransientGust)
		{
			const FKawaiiPhysics_ExternalForce_ProceduralWind* Wind =
				AnimNodeKawaiiPhysicsSimulationPrivate::GetMutableProceduralWindInNode(Item.Force);
			if (Wind && Wind->RuntimeState.IsValid())
			{
				// まだ一度も評価されていない突風は寿命を減らさない（Simulate を飛ばすフレームが続いても、吹く前に消えないように）。
				// 吹いている間も減らさない（終わる時刻は中の突風の時計で決まる）
				if (!Item.bGustEvaluated || Wind->RuntimeState->Gusts.Num > 0)
				{
					continue;
				}
				// 中の突風が空になったフレームから、ノードの物理の時間で TransientGustLifetimeMargin 後に除去する
				if (!Item.bGustCompletionStarted)
				{
					Item.RemainingLifetime = AnimNodeKawaiiPhysicsSimulationPrivate::TransientGustLifetimeMargin;
					Item.bGustCompletionStarted = true;
				}
				Item.RemainingLifetime -= InFrameDeltaTime;
				if (Item.RemainingLifetime <= 0.0f)
				{
					TransientForceStore.Items.RemoveAt(i);
				}
				continue;
			}
		}
		Item.RemainingLifetime -= InFrameDeltaTime;
		if (Item.RemainingLifetime <= 0.0f)
		{
			TransientForceStore.Items.RemoveAt(i);
		}
	}

	auto& PendingForces = TransientForceStore.ConsumingForces;
	auto& PendingGusts = TransientForceStore.ConsumingGusts;
	auto& PendingStops = TransientForceStore.ConsumingStops;
	if (TransientForceStore.Queue.IsValid())
	{
		FScopeLock Lock(&TransientForceStore.Queue->Mutex);
		Swap(PendingForces, TransientForceStore.Queue->PendingForces);
		Swap(PendingGusts, TransientForceStore.Queue->PendingGusts);
		Swap(PendingStops, TransientForceStore.Queue->PendingStops);
	}

	for (FKawaiiPhysicsTransientExternalForce& PendingForce : PendingForces)
	{
		if (FKawaiiPhysics_ExternalForce* Force = PendingForce.Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>())
		{
			// 一時外力は one-shot ではなくストアの寿命で削除する
			Force->bIsOneShot = false;
		}
		TransientForceStore.Items.Emplace(MoveTemp(PendingForce));
	}

	for (const FKawaiiPhysicsTransientGustRequest& PendingGust : PendingGusts)
	{
		AnimNodeKawaiiPhysicsSimulationPrivate::BuildTransientGustForce(*this, PendingGust);
	}

	for (const FKawaiiPhysicsTransientForceStopRequest& PendingStop : PendingStops)
	{
		if (PendingStop.HandleId == 0)
		{
			continue;
		}

		if (!FMath::IsFinite(PendingStop.BlendOutTime) || PendingStop.BlendOutTime <= KINDA_SMALL_NUMBER)
		{
			for (int32 i = TransientForceStore.Items.Num() - 1; i >= 0; --i)
			{
				if (TransientForceStore.Items[i].HandleId == PendingStop.HandleId)
				{
					TransientForceStore.Items.RemoveAt(i);
				}
			}
			continue;
		}

		for (FKawaiiPhysicsTransientExternalForce& Item : TransientForceStore.Items)
		{
			if (Item.HandleId != PendingStop.HandleId)
			{
				continue;
			}

			if (FKawaiiPhysics_ExternalForce_ProceduralWind* Wind = AnimNodeKawaiiPhysicsSimulationPrivate::GetMutableProceduralWindInNode(Item.Force))
			{
				Wind->RequestGustStop(PendingStop.BlendOutTime);
			}
			else
			{
				Item.RemainingLifetime = FMath::Min(Item.RemainingLifetime, FMath::Max(PendingStop.BlendOutTime, 0.0f));
			}
		}
	}

	while (TransientForceStore.Items.Num() > MaxTransientExternalForces)
	{
		UE_LOG(LogKawaiiPhysics, Verbose,
		       TEXT("Transient external force cap exceeded; dropping oldest force. HandleId=%lld"),
		       static_cast<long long>(TransientForceStore.Items[0].HandleId));
		TransientForceStore.Items.RemoveAt(0);
	}
	PendingForces.Reset();
	PendingGusts.Reset();
	PendingStops.Reset();
}

bool FAnimNode_KawaiiPhysics::ConsumeAndAdvancePhysicsSettingsMultipliers(const float InFrameDeltaTime)
{
	auto FindSettingsMultiplierByHandle =
		[this](const int64 HandleId) -> FKawaiiPhysicsActiveSettingsMultiplier*
		{
			for (FKawaiiPhysicsActiveSettingsMultiplier& Item : TransientForceStore.SettingsMultiplierItems)
			{
				if (Item.HandleId == HandleId)
				{
					return &Item;
				}
			}
			return nullptr;
		};

	auto StopSettingsMultiplierAtIndex =
		[this](const int32 Index, const float BlendOutTime)
		{
			if (!TransientForceStore.SettingsMultiplierItems.IsValidIndex(Index))
			{
				return;
			}

			FKawaiiPhysicsActiveSettingsMultiplier& Item = TransientForceStore.SettingsMultiplierItems[Index];
			if (BlendOutTime <= KINDA_SMALL_NUMBER)
			{
				TransientForceStore.SettingsMultiplierItems.RemoveAt(Index);
				return;
			}

			if (Item.bExternallyDriven)
			{
				Item.PeakAlpha = Item.DrivenAlpha;
			}
			else
			{
				// 現在の適用率を PeakAlpha へ畳み込み、そこから decay だけのエンベロープでフェードさせる。
				// 乗算なのでフェード中の再Stopでも適用率が跳ね上がらない
				const float CurrentAlpha = Item.bInfiniteHold
					                           ? (Item.RiseTime > 0.0f
						                              ? FMath::Clamp(Item.ElapsedTime / Item.RiseTime, 0.0f, 1.0f)
						                              : 1.0f)
					                           : KawaiiPhysics::EvaluateEnvelopeAlpha01(
						                           Item.RiseTime, Item.HoldTime, Item.DecayTime, Item.ElapsedTime);
				Item.PeakAlpha *= CurrentAlpha;
			}

			Item.bInfiniteHold = false;
			Item.bExternallyDriven = false;
			Item.DrivenAlpha = 0.0f;
			Item.LeaseEvaluations = 0;
			Item.LeaseRemaining = 0;
			Item.LeaseExpireBlendOutTime = 0.2f;
			Item.RiseTime = 0.0f;
			Item.HoldTime = 0.0f;
			Item.DecayTime = BlendOutTime;
			Item.ElapsedTime = 0.0f;
		};

	// 取り込み前に進めることで、このフレームで積まれた時間型は α=0（rise 開始点）から始まる
	for (FKawaiiPhysicsActiveSettingsMultiplier& Item : TransientForceStore.SettingsMultiplierItems)
	{
		Item.ElapsedTime += InFrameDeltaTime;
		if (Item.bExternallyDriven && Item.LeaseEvaluations > 0)
		{
			--Item.LeaseRemaining;
		}
	}

	auto& PendingSets = TransientForceStore.ConsumingSettingsMultiplierPushes;
	auto& PendingOverrides = TransientForceStore.ConsumingSettingsMultipliers;
	auto& PendingStops = TransientForceStore.ConsumingSettingsMultiplierStops;
	if (TransientForceStore.Queue.IsValid())
	{
		FScopeLock Lock(&TransientForceStore.Queue->Mutex);
		Swap(PendingSets, TransientForceStore.Queue->PendingSettingsMultiplierPushes);
		Swap(PendingOverrides, TransientForceStore.Queue->PendingSettingsMultipliers);
		Swap(PendingStops, TransientForceStore.Queue->PendingSettingsMultiplierStops);
	}

	for (const FKawaiiPhysicsSettingsMultiplierPushRequest& PendingSet : PendingSets)
	{
		if (PendingSet.HandleId == 0)
		{
			continue;
		}

		FKawaiiPhysicsActiveSettingsMultiplier* Item = FindSettingsMultiplierByHandle(PendingSet.HandleId);
		if (!Item)
		{
			Item = &TransientForceStore.SettingsMultiplierItems.AddDefaulted_GetRef();
			Item->HandleId = PendingSet.HandleId;
		}

		Item->Scale = PendingSet.Scale;
		Item->DrivenAlpha = PendingSet.Alpha;
		Item->LeaseEvaluations = PendingSet.LeaseEvaluations;
		Item->LeaseRemaining = PendingSet.LeaseEvaluations;
		Item->LeaseExpireBlendOutTime = PendingSet.LeaseExpireBlendOutTime;
		Item->bInfiniteHold = false;
		Item->bExternallyDriven = true;
		Item->PeakAlpha = 1.0f;
		Item->RiseTime = 0.0f;
		Item->HoldTime = 0.0f;
		Item->DecayTime = 0.0f;
		Item->ElapsedTime = 0.0f;
	}

	for (const FKawaiiPhysicsSettingsMultiplierRequest& PendingOverride : PendingOverrides)
	{
		FKawaiiPhysicsActiveSettingsMultiplier* ExistingItem = FindSettingsMultiplierByHandle(PendingOverride.HandleId);
		FKawaiiPhysicsActiveSettingsMultiplier& Item =
			ExistingItem ? *ExistingItem : TransientForceStore.SettingsMultiplierItems.AddDefaulted_GetRef();
		Item.Scale = PendingOverride.Scale;
		Item.RiseTime = PendingOverride.RiseTime;
		Item.HoldTime = PendingOverride.HoldTime;
		Item.DecayTime = PendingOverride.DecayTime;
		Item.ElapsedTime = 0.0f;
		Item.PeakAlpha = 1.0f;
		Item.HandleId = PendingOverride.HandleId;
		Item.bInfiniteHold = PendingOverride.bInfiniteHold;
		Item.bExternallyDriven = false;
		Item.DrivenAlpha = 0.0f;
		Item.LeaseEvaluations = 0;
		Item.LeaseRemaining = 0;
		Item.LeaseExpireBlendOutTime = 0.2f;
	}

	for (const FKawaiiPhysicsTransientForceStopRequest& PendingStop : PendingStops)
	{
		if (PendingStop.HandleId == 0)
		{
			continue;
		}

		for (int32 i = TransientForceStore.SettingsMultiplierItems.Num() - 1; i >= 0; --i)
		{
			FKawaiiPhysicsActiveSettingsMultiplier& Item = TransientForceStore.SettingsMultiplierItems[i];
			if (Item.HandleId != PendingStop.HandleId)
			{
				continue;
			}

			StopSettingsMultiplierAtIndex(i, PendingStop.BlendOutTime);
		}
	}

	for (int32 i = TransientForceStore.SettingsMultiplierItems.Num() - 1; i >= 0; --i)
	{
		const FKawaiiPhysicsActiveSettingsMultiplier& Item = TransientForceStore.SettingsMultiplierItems[i];
		if (!Item.bExternallyDriven || Item.LeaseEvaluations <= 0 || Item.LeaseRemaining > 0)
		{
			continue;
		}

		UE_LOG(LogKawaiiPhysics, Verbose,
		       TEXT("Externally driven physics settings multiplier lease expired. HandleId=%lld BlendOutTime=%.3f"),
		       static_cast<long long>(Item.HandleId), Item.LeaseExpireBlendOutTime);
		StopSettingsMultiplierAtIndex(i, Item.LeaseExpireBlendOutTime);
	}

	for (int32 i = TransientForceStore.SettingsMultiplierItems.Num() - 1; i >= 0; --i)
	{
		const FKawaiiPhysicsActiveSettingsMultiplier& Item = TransientForceStore.SettingsMultiplierItems[i];
		if (!Item.bExternallyDriven && !Item.bInfiniteHold &&
			Item.ElapsedTime >= Item.RiseTime + Item.HoldTime + Item.DecayTime)
		{
			TransientForceStore.SettingsMultiplierItems.RemoveAt(i);
		}
	}

	while (TransientForceStore.SettingsMultiplierItems.Num() > MaxPhysicsSettingsMultipliers)
	{
		const FKawaiiPhysicsActiveSettingsMultiplier& DroppedItem = TransientForceStore.SettingsMultiplierItems[0];
#if !UE_BUILD_SHIPPING
		if (DroppedItem.bInfiniteHold &&
			!WarnedInfiniteHoldSettingsMultiplierEvictionHandleIds.Contains(DroppedItem.HandleId))
		{
			if (WarnedInfiniteHoldSettingsMultiplierEvictionHandleIds.Num() >= MaxWarnedInfiniteHoldSettingsMultiplierEvictionHandleIds)
			{
				// 再 init まで無制限に増えないよう上限で丸ごとリセット。警告が再度出ることは許容
				WarnedInfiniteHoldSettingsMultiplierEvictionHandleIds.Reset();
			}
			WarnedInfiniteHoldSettingsMultiplierEvictionHandleIds.Add(DroppedItem.HandleId);
			UE_LOG(LogKawaiiPhysics, Warning,
			       TEXT("Infinite-hold physics settings multiplier cap exceeded; dropping oldest override. HandleId=%lld Type=InfiniteHold"),
			       static_cast<long long>(DroppedItem.HandleId));
		}
		else
#endif
		{
			UE_LOG(LogKawaiiPhysics, Verbose,
			       TEXT("Physics settings multiplier cap exceeded; dropping oldest override. HandleId=%lld Type=%s"),
			       static_cast<long long>(DroppedItem.HandleId),
			       DroppedItem.bExternallyDriven ? TEXT("Driven") : (DroppedItem.bInfiniteHold ? TEXT("InfiniteHold") : TEXT("Timed")));
		}
		TransientForceStore.SettingsMultiplierItems.RemoveAt(0);
	}

	PendingSets.Reset();
	PendingOverrides.Reset();
	PendingStops.Reset();
	return !TransientForceStore.SettingsMultiplierItems.IsEmpty();
}

void FAnimNode_KawaiiPhysics::SimulateModifyBones(FComponentSpacePoseContext& Output,
                                                  const FTransform& ComponentTransform)
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_SimulateModifyBones);
	KAWAIIPHYSICS_SCOPE_TIMING_WITH_STAT(SimulateModifyBones);

	// 一時停止中（dt=0）にボーンを作り直しても、出力処理が根元ボーンの親を参照しないよう先に判定する
	ResolveSkipSimulateFlags();

	if (DeltaTime <= 0.0f)
	{
		return;
	}

	// このフレームの実dtを保持（サブステップ中は DeltaTime を FixedDt として扱うため別保存）
	FrameDeltaTime = DeltaTime;

	const USkeletalMeshComponent* SkelComp = Output.AnimInstanceProxy->GetSkelMeshComponent();

	// World Collision のクエリ設定はフレーム内で不変のため、サブステップ×ボーンのループ前に一度だけ構築する
	if (bAllowWorldCollision && SkelComp)
	{
		PrepareWorldCollisionQueryCaches(SkelComp);
	}

#if KAWAIIPHYSICS_CSV_STATS
	if (bCsvCountersActive)
	{
		CsvNumSimulatedBones = 0;
		CsvNumForceBones = 0;
		CsvNumActiveConstraints = 0;
		for (const FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			if (!Bone.bSkipSimulate)
			{
				++CsvNumSimulatedBones;
				if (!Bone.bBridgeDummy && !(Bone.bInterBoneDummy && bBoneSubdivisionCollisionOnly))
				{
					++CsvNumForceBones;
				}
			}
		}
		for (const FModifyBoneConstraint& Constraint : MergedBoneConstraints)
		{
			if (Constraint.IsValid() && ModifyBones.IsValidIndex(Constraint.ModifyBoneIndex1)
				&& ModifyBones.IsValidIndex(Constraint.ModifyBoneIndex2))
			{
				++CsvNumActiveConstraints;
			}
		}
	}
#endif

	// Gravity
	GravityInSimSpace = ConvertSimulationSpaceVector(Output,
	                                                 bUseWorldSpaceGravity
		                                                 ? EKawaiiPhysicsSimulationSpace::WorldSpace
		                                                 : EKawaiiPhysicsSimulationSpace::ComponentSpace,
	                                                 SimulationSpace, Gravity);
	if (bUseDefaultGravityZProjectSetting)
	{
		GravityInSimSpace *= FMath::Abs(UPhysicsSettings::Get()->DefaultGravityZ);
	}

	// SimpleExternalForce: SimulationSpace で一度だけ計算（ボーンごとの空間変換を避ける）
	if (!SimpleExternalForce.IsNearlyZero())
	{
		if (bUseWorldSpaceSimpleExternalForce)
		{
			SimpleExternalForceInSimSpace = ConvertSimulationSpaceVector(
				Output,
				EKawaiiPhysicsSimulationSpace::WorldSpace,
				SimulationSpace,
				SimpleExternalForce);
		}
		else
		{
			SimpleExternalForceInSimSpace = SimpleExternalForce;
		}
	}
	else
	{
		SimpleExternalForceInSimSpace = FVector::ZeroVector;
	}

	// External Force : PreApply
	if (SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
	{
		// PreApply が入力を変更しても、このフレームの重力・Simple External Force は従来と同じ入力で固定する。
		// ワールドから Component への変換と重力倍率はフレームに一度だけ求める。
		GravityInComponentSpace = ConvertSimulationSpaceVector(Output,
			bUseWorldSpaceGravity ? EKawaiiPhysicsSimulationSpace::WorldSpace
				: EKawaiiPhysicsSimulationSpace::ComponentSpace,
			EKawaiiPhysicsSimulationSpace::ComponentSpace, Gravity);
		if (bUseDefaultGravityZProjectSetting)
		{
			GravityInComponentSpace *= FMath::Abs(UPhysicsSettings::Get()->DefaultGravityZ);
		}
		SimpleExternalForceInComponentSpace = bUseWorldSpaceSimpleExternalForce && !SimpleExternalForce.IsNearlyZero()
			? ConvertSimulationSpaceVector(Output, EKawaiiPhysicsSimulationSpace::WorldSpace,
				EKawaiiPhysicsSimulationSpace::ComponentSpace, SimpleExternalForce)
			: FVector::ZeroVector;
	}

	// 仮想 PreApply の外で進め、Super を呼ばない派生でも前の評価の準備を無効にする。
	// 永続外力と一時外力で同じ番号を使い、折り返し時も未準備の 0 は使わない。
	if (++ExternalForcePreApplySerial == 0)
	{
		++ExternalForcePreApplySerial;
	}

	// 注: foreach を使うと問題が起きうる（ranged-for 中に配列が変化する）
	for (int i = 0; i < CustomExternalForces.Num(); ++i)
	{
		if (CustomExternalForces[i])
		{
			CustomExternalForces[i]->PreApply(*this, SkelComp);
		}
	}
	// 実行時に追加された外力（AddExternalForce・一時外力）は、ノードの Initialize を通っていないので最初に使う前に初期化する
	const auto EnsureExternalForceInitialized = [&Output](FKawaiiPhysics_ExternalForce& Force)
	{
		if (!Force.IsRuntimeInitialized())
		{
			Force.Initialize(FAnimationInitializeContext(Output.AnimInstanceProxy));
			Force.MarkRuntimeInitialized();
		}
	};
	for (int i = 0; i < ExternalForces.Num(); ++i)
	{
		if (ExternalForces[i].IsValid())
		{
			auto& Force = ExternalForces[i].GetMutable<FKawaiiPhysics_ExternalForce>();
			EnsureExternalForceInitialized(Force);
			Force.PreApply(*this, Output);
			// ボーンフィルタの判定表は PreApply（派生側の処理を含む）が終わってから作る
			Force.RefreshBoneFilterCache(*this);
		}
	}
	for (int i = 0; i < TransientForceStore.Items.Num(); ++i)
	{
		auto& Item = TransientForceStore.Items[i];
		if (Item.Force.IsValid())
		{
			if (auto* Force = Item.Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>())
			{
				EnsureExternalForceInitialized(*Force);
				if (Item.bIsTransientGust)
				{
					auto* Wind = AnimNodeKawaiiPhysicsSimulationPrivate::GetMutableProceduralWindInNode(Item.Force);
					if (Wind)
					{
						if (Wind->RuntimeState.IsValid())
						{
							Wind->RuntimeState->bUseInheritedClock = false;
							if (Item.SourceWind)
							{
								auto& State = *Wind->RuntimeState;
								// 下で切り離すときも、要求時の元の時刻から自分の時計で続ける
								if (!Item.bGustEvaluated)
								{
									State.Time = Item.SourceTimeAtRequest;
									State.UnscaledTime = Item.SourceUnscaledTimeAtRequest;
								}
								const auto* Source = ExternalForces.IsValidIndex(Item.SourceForceIndex)
									? AnimNodeKawaiiPhysicsSimulationPrivate::GetMutableProceduralWindInNode(ExternalForces[Item.SourceForceIndex]) : nullptr;
								// Publisher の風が無効な間は元の時計が止まる。写し続けると突風が終わらないので、元の風が無効なときと同じく自分の時計で続ける
								// 元の時計が前回写した時刻より戻ったとき（Publisher のリセットや、時計の若い Publisher の採用）も、
								// 写し続けると時計が追いつくまで突風が止まり、その後に吹き直すので、同じく自分の時計で続ける
								if (Source != Item.SourceWind || !Source || !Source->bIsEnabled || !Source->RuntimeState.IsValid() ||
									Source->RuntimeState->bPublisherWindDisabled ||
									(Item.bGustEvaluated &&
										(AnimNodeKawaiiPhysicsSimulationPrivate::IsClockRewound(
											State.InheritedTime, Source->RuntimeState->Time) ||
										AnimNodeKawaiiPhysicsSimulationPrivate::IsClockRewound(
											State.InheritedUnscaledTime, Source->RuntimeState->UnscaledTime))))
								{
									Item.SourceWind = nullptr;
									Item.SourceForceIndex = INDEX_NONE;
								}
								else
								{
									// 要求を取り込んでから最初の評価までに元の時計が戻ったら、要求時の時刻から始めると時計が追いつくまで吹かないので、
									// 戻った後の時計から始める。まだ吹いていないので、切り離さずに元の時刻を写し続ける
									if (!Item.bGustEvaluated &&
										(AnimNodeKawaiiPhysicsSimulationPrivate::IsClockRewound(
											State.Time, Source->RuntimeState->Time) ||
										AnimNodeKawaiiPhysicsSimulationPrivate::IsClockRewound(
											State.UnscaledTime, Source->RuntimeState->UnscaledTime)))
									{
										AnimNodeKawaiiPhysicsSimulationPrivate::ResetTransientGustClockToSource(
											State, *Source, GetStepDeltaTime());
									}
									State.bUseInheritedClock = true;
									State.InheritedTime = Source->RuntimeState->Time;
									State.InheritedUnscaledTime = Source->RuntimeState->UnscaledTime;
									State.InheritedClockGeneration = Source->RuntimeState->ClockGeneration;
								}
							}
						}
						Item.bGustEvaluated = true;
					}
				}
				Force->PreApply(*this, Output);
				Force->RefreshBoneFilterCache(*this);
			}
		}
	}

	// ===== サブステップ設定キャッシュ（毎フレーム1回） =====
	const UKawaiiPhysicsDeveloperSettings* KawaiiSettings = GetDefault<UKawaiiPhysicsDeveloperSettings>();
	bUseFixedSubsteppingCached = KawaiiSettings->bUseFixedSubstepping;
	MaxSubstepsCached = FMath::Max(1, KawaiiSettings->MaxSubsteps);

	StepSubsteps(Output, ComponentTransform, SkelComp);
}

void FAnimNode_KawaiiPhysics::ResolveSkipSimulateFlags()
{
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		// bridge dummyは縦親(ParentIndex<0)を持たないが、コリジョン代理として非skipにする
		// （Simulate()/長さ復元は別途スキップ。下のParentIndex<0分岐に落ちると誤ってskip&Pose固定される）
		if (Bone.bBridgeDummy)
		{
			Bone.bSkipSimulate = false;
			continue;
		}

		if (Bone.BoneRef.BoneIndex < 0 && !Bone.bDummy)
		{
			Bone.bSkipSimulate = true;
			continue;
		}

		if (Bone.ParentIndex < 0)
		{
			// root: kinematic。実ポーズ追従（PrevLocation/Location更新）は SimulateOnce 内で、
			// サブステップ補間後のポーズに対して毎ステップ行う。
			Bone.bSkipSimulate = true;
			continue;
		}

		Bone.bSkipSimulate = false;
	}
}

void FAnimNode_KawaiiPhysics::StepSubsteps(FComponentSpacePoseContext& Output,
	const FTransform& ComponentTransform, const USkeletalMeshComponent* SkelComp)
{

	// 現フレームのポーズ目標をスナップショット（サブステップ中 PoseLocation を補間で上書きするため退避）。
	// 初回/リセット後は前フレーム値と出力補間のオフセットを現在値で初期化（補間で飛ばないように）。
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		Bone.CurrentPoseLocation = Bone.PoseLocation;
		Bone.CurrentPoseRotation = Bone.PoseRotation;
		if (!bSubstepPoseInitialized)
		{
			Bone.PrevPoseLocation = Bone.PoseLocation;
			Bone.PrevPoseRotation = Bone.PoseRotation;
			ResetSubstepPoseOffsets(Bone);
		}
	}
	bSubstepPoseInitialized = true;

	if (!bUseFixedSubsteppingCached)
	{
		bUseBaseBoneStepTransforms = false;
		// ===== Legacy: 実フレーム時間で1ステップ（GetStepDeltaTime()==DeltaTime） =====
		bInSubstep = false;
		SimulateOnce(Output, ComponentTransform, SkelComp);
		CapturePlanarCollisionStep();
		DeltaTimeOld = DeltaTime;
		PreSkelCompTransformConsumeFraction = 1.0f; // legacyは毎フレーム全消費
		// legacyはオフセットを更新しないため、固定サブステップへ切り替えたら初期化し直す
		bSubstepPoseInitialized = false;
	}
	else
	{
		// ===== 固定タイムステップ・サブステップ =====
		const FKawaiiPhysicsSubstepPlan Plan = ComputeSubstepPlan(
			SubstepAccumulator, FrameDeltaTime, MaxSubstepsCached, GetEffectiveTargetFramerate());
		const float FixedDt = Plan.FixedDt;
		SubstepAccumulator = Plan.RemainingAccumulator;
#if !UE_BUILD_SHIPPING
		const float RawElapsed = Plan.RawElapsed;
		const float DroppedTime = Plan.DroppedTime;
		// TimeScale を掛けなければ収まっていた時間だけを捨てた場合に知らせる（ヒッチによる破棄は従来どおり黙って捨てる）
		const float EffectiveTimeScale = GetEffectiveTimeScale();
		if (DroppedTime > 0.0f && EffectiveTimeScale > 1.0f &&
			RawElapsed - FrameDeltaTime + FrameDeltaTime / EffectiveTimeScale <= MaxSubstepsCached * FixedDt)
		{
			KAWAII_LOG_NODE_WARNING_ONCE(bTimeScaleDroppedTimeWarned, LogKawaiiPhysics,
				TEXT("TimeScale %.2f needs more than MaxSubsteps (%d) steps per frame at TargetFramerate %d, so the extra time is dropped and the physics runs slower than requested. Raise MaxSubsteps or lower TimeScale."),
				EffectiveTimeScale, MaxSubstepsCached, GetEffectiveTargetFramerate());
		}
#endif
		const int32 NumSteps = Plan.NumSteps;
		const float MoveFrac = Plan.MoveFrac;
		PreSkelCompTransformConsumeFraction = Plan.ConsumeFraction;
		const FVector FullSkelCompMove = SkelCompMoveVector;
		const FQuat FullSkelCompRot = SkelCompMoveRotation;
		bUseBaseBoneStepTransforms = SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace &&
			(NumSteps > 1 || MoveFrac < 1.0f);
		const FTransform BaseBoneStart = PrevBaseBoneSpace2ComponentSpace;
		const FTransform& BaseBoneEnd = CurrentEvalSimSpaceCache.TargetSpaceToComponent;
		const FVector FrameGravityInSimSpace = GravityInSimSpace;
		const FVector FrameSimpleExternalForceInSimSpace = SimpleExternalForceInSimSpace;

		bInSubstep = true;
		StepDeltaTime = FixedDt;
		DeltaTimeOld = FixedDt;
		for (int32 SubstepIndex = 0; SubstepIndex < NumSteps; ++SubstepIndex)
		{
			if (bUseBaseBoneStepTransforms)
			{
				BaseBoneStepPrevToComponent = ComputeBaseBoneStepTransform(
					BaseBoneStart, BaseBoneEnd, SubstepIndex * MoveFrac);
				const FTransform StepCurrent = ComputeBaseBoneStepTransform(
					BaseBoneStart, BaseBoneEnd, (SubstepIndex + 1) * MoveFrac);
				BaseBoneStepComponentToCurrent = StepCurrent.Inverse();
				GravityInSimSpace = BaseBoneStepComponentToCurrent.TransformVector(GravityInComponentSpace);
				if (bUseWorldSpaceSimpleExternalForce)
				{
					SimpleExternalForceInSimSpace = BaseBoneStepComponentToCurrent.TransformVector(SimpleExternalForceInComponentSpace);
				}
			}
			// 注: ローカル名は基底クラスのメンバ Alpha（ブレンド係数）を隠さないよう SubstepAlpha とする
			const float SubstepAlpha = static_cast<float>(SubstepIndex + 1) / static_cast<float>(NumSteps);

			// ポーズ目標をサブステップ補間
			for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
			{
				Bone.PoseLocation = FMath::Lerp(Bone.PrevPoseLocation, Bone.CurrentPoseLocation, SubstepAlpha);
				Bone.PoseRotation = FQuat::Slerp(Bone.PrevPoseRotation, Bone.CurrentPoseRotation, SubstepAlpha).GetNormalized();
			}

			// world移動の分配分だけを適用させる（Simulateはメンバを参照するため一時設定）
			SkelCompMoveVector = FullSkelCompMove * MoveFrac;
			SkelCompMoveRotation = FQuat::Slerp(FQuat::Identity, FullSkelCompRot, MoveFrac).GetNormalized();

			SimulateOnce(Output, ComponentTransform, SkelComp);
			CapturePlanarCollisionStep();
			CaptureSubstepPoseOffsets();
		}
		bInSubstep = false;
		if (bUseBaseBoneStepTransforms)
		{
			GravityInSimSpace = FrameGravityInSimSpace;
			SimpleExternalForceInSimSpace = FrameSimpleExternalForceInSimSpace;
		}
		bUseBaseBoneStepTransforms = false;

		// world移動メンバを元へ（次フレームの UpdateSkelCompMove で再計算されるが安全のため）
		SkelCompMoveVector = FullSkelCompMove;
		SkelCompMoveRotation = FullSkelCompRot;

		// PoseLocation を現フレームの真値へ戻す（出力・次フレーム捕捉の整合）
		for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			Bone.PoseLocation = Bone.CurrentPoseLocation;
			Bone.PoseRotation = Bone.CurrentPoseRotation;
		}
	}

	// 次フレームのポーズ補間用に現フレーム値を確定
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		Bone.PrevPoseLocation = Bone.CurrentPoseLocation;
		Bone.PrevPoseRotation = Bone.CurrentPoseRotation;
	}
}

FAnimNode_KawaiiPhysics::FKawaiiPhysicsSubstepPlan FAnimNode_KawaiiPhysics::ComputeSubstepPlan(
	float InSubstepAccumulator, float InFrameDeltaTime, int32 InMaxSubsteps, int32 InTargetFramerate)
{
	float Accumulator = InSubstepAccumulator;
	const float FixedDt = 1.0f / InTargetFramerate;
	// クランプ前の蓄積実時間
	const float RawElapsed = FMath::Max(Accumulator + InFrameDeltaTime, KINDA_SMALL_NUMBER);
	// spiral of death 防止：超過分は破棄
	Accumulator = FMath::Min(RawElapsed, InMaxSubsteps * FixedDt);
	const float DroppedTime = RawElapsed - Accumulator; // クランプで破棄された時間
	const int32 NumSteps = FMath::FloorToInt(Accumulator / FixedDt);
	Accumulator -= NumSteps * FixedDt;

	// world移動を各サブステップへ分配。RawElapsed 基準にし、ステップ未消費(NumSteps==0)でも取りこぼし/二重適用しない。
	const float MoveFrac = FixedDt / RawElapsed;
	// PreSkelCompTransform を「消費(NumSteps*FixedDt)＋破棄(DroppedTime)」割合だけ前進させ残りを繰り越す。破棄分は復活させない（超過分破棄と整合）。
	const float ConsumeFraction =
		FMath::Clamp((NumSteps * FixedDt + DroppedTime) / RawElapsed, 0.0f, 1.0f);
	return {FixedDt, RawElapsed, DroppedTime, Accumulator, MoveFrac, ConsumeFraction, NumSteps};
}

void FAnimNode_KawaiiPhysics::SimulateOnce(FComponentSpacePoseContext& Output,
                                           const FTransform& ComponentTransform,
                                           const USkeletalMeshComponent* SkelComp)
{
#if KAWAIIPHYSICS_CSV_STATS
	if (bCsvCountersActive)
	{
		++CsvNumSubsteps;
		CsvNumConstraintIterations += CsvNumActiveConstraints *
			(FMath::Max(0, BoneConstraintIterationCountBeforeCollision) + FMath::Max(0, BoneConstraintIterationCountAfterCollision));

		// one-shot の外力は各ステップ末尾の PostApply で外れるため、外力の数はステップごとに数え直す
		int32 NumActiveForces = 0;
		for (const auto& Force : CustomExternalForces)
		{
			NumActiveForces += Force && Force->bIsEnabled ? 1 : 0;
		}
		for (auto& Force : ExternalForces)
		{
			if (Force.IsValid())
			{
				NumActiveForces += Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>()->bIsEnabled ? 1 : 0;
			}
		}
		for (FKawaiiPhysicsTransientExternalForce& Item : TransientForceStore.Items)
		{
			if (Item.Force.IsValid())
			{
				NumActiveForces += Item.Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>()->bIsEnabled ? 1 : 0;
			}
		}
		CsvNumExternalForces += NumActiveForces * CsvNumForceBones;
	}
#endif
	{
		KAWAIIPHYSICS_SCOPE_TIMING(Integrate);
		// root bone（ParentIndex<0）の kinematic follow: （補間済み）ポーズへ追従。
		// 元の skip ループから移設。サブステップ毎に補間ポーズへ追従させる。
		for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			if (Bone.ParentIndex < 0 && !Bone.bBridgeDummy && !(Bone.BoneRef.BoneIndex < 0 && !Bone.bDummy))
			{
				Bone.PrevLocation = Bone.Location;
				Bone.Location = Bone.PoseLocation;
			}
		}

		// Simulate（Exponent は GetStepDeltaTime ベース。サブステップ時は TargetFramerate*FixedDt=1）
		const int32 EffectiveTargetFramerate = GetEffectiveTargetFramerate();
		const float Exponent = EffectiveTargetFramerate * GetStepDeltaTime();
		for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			if (Bone.bSkipSimulate)
			{
				continue;
			}

			// コリジョン専用モード: 積分をスキップし、実端点から位置を決めてコリジョンに参加させる。
			if (Bone.bInterBoneDummy && bBoneSubdivisionCollisionOnly)
			{
				continue;
			}

			// bridge dummyは常にSimulate()をスキップ（縦親が無くModifyBones[ParentIndex]参照でクラッシュする）
			if (Bone.bBridgeDummy)
			{
				continue;
			}

			Simulate(Bone, ComponentTransform, Exponent, SkelComp, Output);
		}

		// コリジョン専用モード: 全実ボーンのシミュレーション完了後、シミュレーション済みのLocation間にダミーを配置
		if (bBoneSubdivisionCollisionOnly)
		{
			for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
			{
				if (Bone.bInterBoneDummy)
				{
					if (!ensureMsgf(ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex) &&
					                ModifyBones.IsValidIndex(Bone.InterBoneRealChildIndex),
					                TEXT("KawaiiPhysics: invalid inter-bone dummy endpoint index.")))
					{
						continue;
					}

					Bone.PrevLocation = Bone.Location;
					Bone.Location = FMath::Lerp(
						ModifyBones[Bone.InterBoneRealParentIndex].Location,
						ModifyBones[Bone.InterBoneRealChildIndex].Location,
						Bone.InterBoneAlpha);
				}
			}
		}

		// bridge dummy（横方向Constraintのコリジョン代理）を端点間で配置。
		// bBoneSubdivisionCollisionOnlyに依らず常に実行。縦dummyの後（大きいindex）に走るため端点は配置済み。
		{
			SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_BridgeDummy);
			const FBoneContainer& BoneContainer = Output.Pose.GetPose().GetBoneContainer();
			for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
			{
				if (!Bone.bBridgeDummy)
				{
					continue;
				}

				if (!ensureMsgf(ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex) &&
				                ModifyBones.IsValidIndex(Bone.InterBoneRealChildIndex),
				                TEXT("KawaiiPhysics: invalid bridge dummy endpoint index.")))
				{
					continue;
				}

				const FKawaiiPhysicsModifyBone& EndA = ModifyBones[Bone.InterBoneRealParentIndex];
				const FKawaiiPhysicsModifyBone& EndB = ModifyBones[Bone.InterBoneRealChildIndex];

				// LOD安全: 実ボーン端点がLODでカルされていればproxyを無効化し後続コリジョンループからも除外（stale位置で誤判定しない）。
				// 次フレーム冒頭のダミー配置ループで bSkipSimulate=false に戻り再評価される。
				if ((!EndA.bDummy && EndA.BoneRef.BoneIndex >= 0 && EndA.BoneRef.GetCompactPoseIndex(BoneContainer) < 0) ||
					(!EndB.bDummy && EndB.BoneRef.BoneIndex >= 0 && EndB.BoneRef.GetCompactPoseIndex(BoneContainer) < 0))
				{
					Bone.bSkipSimulate = true;
					continue;
				}

				Bone.PrevLocation = Bone.Location;
				Bone.Location = FMath::Lerp(EndA.Location, EndB.Location, Bone.InterBoneAlpha);
				// LERP基準位置をPoseLocationに退避（押し出し量 = Location - PoseLocation を測るため。bridge dummyのPoseLocationは他で未使用）。
				Bone.PoseLocation = Bone.Location;
			}
		}

		// 外力の PostApply
		FKawaiiPhysicsExternalForcePostApply::Apply(*this, Output);
		for (int i = 0; i < TransientForceStore.Items.Num(); ++i)
		{
			if (TransientForceStore.Items[i].Force.IsValid())
			{
				if (auto* Force = TransientForceStore.Items[i].Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>())
				{
					Force->PostApply(*this, Output);
				}
			}
		}
	}

	{
		KAWAIIPHYSICS_SCOPE_TIMING(Collision);
#if KAWAIIPHYSICS_CSV_STATS
		if (bCsvCountersActive)
		{
			const auto CountEnabledShapes = [](const auto& Limits)
			{
				int32 Count = 0;
				for (const auto& Limit : Limits)
				{
					Count += Limit.bEnable ? 1 : 0;
				}
				return Count;
			};
			if (CsvNumSimulatedBones > 0)
			{
				CsvNumCollisionShapes += CountEnabledShapes(SphericalLimits) + CountEnabledShapes(SphericalLimitsData)
					+ CountEnabledShapes(CapsuleLimits) + CountEnabledShapes(CapsuleLimitsData)
					+ CountEnabledShapes(TaperedCapsuleLimits) + CountEnabledShapes(TaperedCapsuleLimitsData)
					+ CountEnabledShapes(BoxLimits) + CountEnabledShapes(BoxLimitsData)
					+ CountEnabledShapes(PlanarLimits) + CountEnabledShapes(PlanarLimitsData);
				if (bUseSharedCollision && !bSharedCollisionSource)
				{
					CsvNumCollisionShapes += CountEnabledShapes(SharedSphericalLimits) + CountEnabledShapes(SharedCapsuleLimits)
						+ CountEnabledShapes(SharedTaperedCapsuleLimits) + CountEnabledShapes(SharedBoxLimits)
						+ CountEnabledShapes(SharedPlanarLimits);
				}
				if (bUseSimpleWorldCollision && CVarSimpleWorldCollisionEnable.GetValueOnAnyThread())
				{
					CsvNumCollisionShapes += CountEnabledShapes(SimpleWorldSphericalLimits)
						+ CountEnabledShapes(SimpleWorldCapsuleLimits) + CountEnabledShapes(SimpleWorldTaperedCapsuleLimits)
						+ CountEnabledShapes(SimpleWorldBoxLimits) + CountEnabledShapes(SimpleWorldGroundBoxLimits)
						+ CountEnabledShapes(SimpleWorldConvexLimits);
				}
			}
		}
#endif

		// ExternalForce::PostApply が substep 毎にコリジョン limit を書き換え得るため、
		// 形状派生値キャッシュは毎ステップ再計算する（コストは形状数オーダーで誤差級）
		PrepareCollisionShapeCaches();
	}

	// コリジョン前の BoneConstraint 補正
	{
		KAWAIIPHYSICS_SCOPE_TIMING(BoneConstraint);
		if (BoneConstraintIterationCountBeforeCollision > 0)
		{
			for (FModifyBoneConstraint& BoneConstraint : MergedBoneConstraints)
			{
				BoneConstraint.Lambda = 0.0f;
			}
			for (int i = 0; i < BoneConstraintIterationCountBeforeCollision; ++i)
			{
				AdjustByBoneConstraints();
			}
		}
	}

	// コリジョンによる補正
	{
		KAWAIIPHYSICS_SCOPE_TIMING(Collision);
		// コリジョン専用ダミーがコリジョン自身で押された分だけを後で取り出せるよう、コリジョン直前の位置を控える
		CaptureCollisionOnlyDummyPreCollision();
		// NOTE: 形状ごとにループを分けると ModifyBones を複数回走査してキャッシュ効率が落ちるため
		// （ボーン数が多いケースで負荷増）、従来どおりボーン外側の1パスで全形状を処理する。
		// World判定の時間は関数内の既存STAT（STAT_KawaiiPhysics_WorldCollision）で計測する。
		int32 NumWorldChecks = 0;
		// CVarでの全体無効化を毎ボーンで再判定しないようループ外でキャッシュ（Updateブロックと同じ条件）
		const bool bApplySimpleWorldCollision = bUseSimpleWorldCollision && CVarSimpleWorldCollisionEnable.GetValueOnAnyThread();
		for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			if (Bone.bSkipSimulate)
			{
				continue;
			}

			SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_AdjustByCollision);

			AdjustBySphereCollision(Bone, SphericalLimits);
			AdjustBySphereCollision(Bone, SphericalLimitsData);
			AdjustByCapsuleCollision(Bone, CapsuleLimits);
			AdjustByCapsuleCollision(Bone, CapsuleLimitsData);
			AdjustByTaperedCapsuleCollision(Bone, TaperedCapsuleLimits);
			AdjustByTaperedCapsuleCollision(Bone, TaperedCapsuleLimitsData);
			AdjustByBoxCollision(Bone, BoxLimits);
			AdjustByBoxCollision(Bone, BoxLimitsData);
			AdjustByPlanarCollision(Bone, PlanarLimits);
			AdjustByPlanarCollision(Bone, PlanarLimitsData);

			// 共有コリジョン（他の KawaiiPhysics ノードから）
			if (bUseSharedCollision && !bSharedCollisionSource)
			{
				AdjustBySphereCollision(Bone, SharedSphericalLimits);
				AdjustByCapsuleCollision(Bone, SharedCapsuleLimits);
				AdjustByTaperedCapsuleCollision(Bone, SharedTaperedCapsuleLimits);
				AdjustByBoxCollision(Bone, SharedBoxLimits);
				AdjustByPlanarCollision(Bone, SharedPlanarLimits);
			}

			// シンプルワールドコリジョン（Subsystemが収集したレベル上のsimple collision）
			if (bApplySimpleWorldCollision)
			{
				AdjustBySphereCollision(Bone, SimpleWorldSphericalLimits);
				AdjustByCapsuleCollision(Bone, SimpleWorldCapsuleLimits);
				AdjustByTaperedCapsuleCollision(Bone, SimpleWorldTaperedCapsuleLimits);
				AdjustByBoxCollision(Bone, SimpleWorldBoxLimits);
				AdjustByBoxCollision(Bone, SimpleWorldGroundBoxLimits);
				AdjustByConvexCollision(Bone, SimpleWorldConvexLimits);
			}

			if (bAllowWorldCollision)
			{
				AdjustByWorldCollision(Output, Bone, SkelComp);
				++NumWorldChecks; // 発行したワールドスイープ回数
			}
		}
		SET_DWORD_STAT(STAT_KawaiiPhysics_NumWorldCollisionChecks, NumWorldChecks);

		// bridge dummy のコリジョン変位を端点ボーンへ転送（実ボーンを押し出すフィードバック本体）。コリジョン後・Constraint/length復元前。
		// Push = Location(押し出し後) - PoseLocation(LERP基準)。端点へ距離比 (1-α):α で配分し Scale で強さ調整。
		ApplyBridgeDummyCollisionFeedback();

		// コリジョン専用ダミーの押し出しを実ボーンへ返す。bridge のフィードバックで動いた実端点を基準に残差を取る
		ApplyCollisionOnlyDummyFeedback();
	}

	// Adjust by Bone Constraints After Collision
	{
		KAWAIIPHYSICS_SCOPE_TIMING(BoneConstraint);
		if (BoneConstraintIterationCountAfterCollision > 0)
		{
			for (FModifyBoneConstraint& BoneConstraint : MergedBoneConstraints)
			{
				BoneConstraint.Lambda = 0.0f;
			}
			for (int i = 0; i < BoneConstraintIterationCountAfterCollision; ++i)
			{
				AdjustByBoneConstraints();
			}
		}
	}

	// Adjust by Limits and Bone Length（角度制限 + 平面制約 + ボーン長復元のO(N)ループをまとめて計測）
	{
		KAWAIIPHYSICS_SCOPE_TIMING(LimitsAndLength);
		{
			SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_AdjustByLimitsAndLength);
			RestoreBoneLengthsAndLimits();
		}
		if (SimulationSpace == EKawaiiPhysicsSimulationSpace::WorldSpace)
		{
			// 衝突後の拘束と長さ復元で裏へ戻った骨だけ、平面の表側へ戻す。
			for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
			{
				if (Bone.bSkipSimulate)
				{
					continue;
				}
				AdjustByPlanarCollision(Bone, PlanarLimits, true);
				AdjustByPlanarCollision(Bone, PlanarLimitsData, true);
				if (bUseSharedCollision && !bSharedCollisionSource)
				{
					AdjustByPlanarCollision(Bone, SharedPlanarLimits, true);
				}
			}
		}
	}
	// 注: DeltaTimeOld は呼び出し元 SimulateModifyBones（legacy=DeltaTime / substep=FixedDt）で設定
}

void FAnimNode_KawaiiPhysics::ApplyBridgeDummyCollisionFeedback()
{
	if (BoneConstraintSubdivisionCount <= 0 || BoneConstraintSubdivisionFeedbackScale <= 0.0f)
	{
		return;
	}

	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_BridgeDummy);
	// 端点ごとに押し出し量と重みを集計し、同じ端点への過剰な押し出しを防ぐ。
	const int32 NumBones = ModifyBones.Num();
	BridgeFeedbackPushScratch.Reset();
	BridgeFeedbackPushScratch.SetNumZeroed(NumBones);
	BridgeFeedbackWeightScratch.Reset();
	BridgeFeedbackWeightScratch.SetNumZeroed(NumBones);

	for (const FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		if (!Bone.bBridgeDummy || Bone.bSkipSimulate ||
			!ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex) ||
			!ModifyBones.IsValidIndex(Bone.InterBoneRealChildIndex))
		{
			continue;
		}

		const FVector Push = Bone.Location - Bone.PoseLocation;
		if (Push.IsNearlyZero())
		{
			continue;
		}

		const auto AddEndpointPush = [this, &Push](int32 EndpointIndex, float Weight)
		{
			const FKawaiiPhysicsModifyBone& Endpoint = ModifyBones[EndpointIndex];
			if (bBoneSubdivisionCollisionOnly && Endpoint.bInterBoneDummy)
			{
				if (!ensureMsgf(ModifyBones.IsValidIndex(Endpoint.InterBoneRealParentIndex) &&
				                ModifyBones.IsValidIndex(Endpoint.InterBoneRealChildIndex),
				                TEXT("KawaiiPhysics: invalid inter-bone dummy endpoint index.")))
				{
					return;
				}
				// 再配置で消えるダミーへの変位は、実端点へ同じ比率で分ける。
				const float ParentWeight = Weight * (1.0f - Endpoint.InterBoneAlpha);
				const float ChildWeight = Weight * Endpoint.InterBoneAlpha;
				BridgeFeedbackPushScratch[Endpoint.InterBoneRealParentIndex] += Push * ParentWeight;
				BridgeFeedbackWeightScratch[Endpoint.InterBoneRealParentIndex] += ParentWeight;
				BridgeFeedbackPushScratch[Endpoint.InterBoneRealChildIndex] += Push * ChildWeight;
				BridgeFeedbackWeightScratch[Endpoint.InterBoneRealChildIndex] += ChildWeight;
			}
			else
			{
				BridgeFeedbackPushScratch[EndpointIndex] += Push * Weight;
				BridgeFeedbackWeightScratch[EndpointIndex] += Weight;
			}
		};

		AddEndpointPush(Bone.InterBoneRealParentIndex, 1.0f - Bone.InterBoneAlpha);
		AddEndpointPush(Bone.InterBoneRealChildIndex, Bone.InterBoneAlpha);
	}

	for (int32 EndpointIdx = 0; EndpointIdx < NumBones; ++EndpointIdx)
	{
		const float W = BridgeFeedbackWeightScratch[EndpointIdx];
		if (W > 0.0f)
		{
			ModifyBones[EndpointIdx].Location +=
				(BridgeFeedbackPushScratch[EndpointIdx] / FMath::Max(1.0f, W)) * BoneConstraintSubdivisionFeedbackScale;
		}
	}
}

void FAnimNode_KawaiiPhysics::CaptureCollisionOnlyDummyPreCollision()
{
	// ダミーが無ければ補正も無いので、サブステップごとに全ボーンを余分にたどらない（初期設定の分割数 0 がこれ）
	if (!bBoneSubdivisionCollisionOnly || !bHasInterBoneDummies)
	{
		return;
	}

	const int32 NumBones = ModifyBones.Num();
	CollisionOnlyDummyPreCollisionScratch.SetNumUninitialized(NumBones);
	for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
	{
		CollisionOnlyDummyPreCollisionScratch[BoneIndex] = ModifyBones[BoneIndex].Location;
	}
}

void FAnimNode_KawaiiPhysics::ApplyCollisionOnlyDummyFeedback()
{
	if (!bBoneSubdivisionCollisionOnly || !bHasInterBoneDummies)
	{
		return;
	}

	const int32 NumBones = ModifyBones.Num();
	if (CollisionOnlyDummyPreCollisionScratch.Num() != NumBones)
	{
		return;
	}

	// 親の近くのダミー（α が小さい）は R/α で補正が大きく増幅されるので、割る値の下限にする
	// （除外すると、親の近くで押されたダミーの押し出しが消える）
	constexpr float MinAlpha = 0.1f;

	CollisionOnlyDummyCorrectionScratch.Reset();
	CollisionOnlyDummyCorrectionScratch.SetNumZeroed(NumBones);
	bool bHasCorrection = false;

	// 候補はすべて同じ状態（補正前の実端点）から求め、最後にまとめて適用する
	for (int32 DummyIndex = 0; DummyIndex < NumBones; ++DummyIndex)
	{
		const FKawaiiPhysicsModifyBone& Dummy = ModifyBones[DummyIndex];
		if (!Dummy.bInterBoneDummy || Dummy.bSkipSimulate ||
			!ModifyBones.IsValidIndex(Dummy.InterBoneRealParentIndex) ||
			!ModifyBones.IsValidIndex(Dummy.InterBoneRealChildIndex))
		{
			continue;
		}

		const FKawaiiPhysicsModifyBone& Parent = ModifyBones[Dummy.InterBoneRealParentIndex];
		const FKawaiiPhysicsModifyBone& Child = ModifyBones[Dummy.InterBoneRealChildIndex];
		if (Child.bSkipSimulate)
		{
			continue;
		}

		// ダミー自身がコリジョンで押された向き。押されていないダミーは何も返さない
		// （端点だけが押された・拘束で動いた場合に、その動きを打ち消さないため）
		const FVector Push = Dummy.Location - CollisionOnlyDummyPreCollisionScratch[DummyIndex];
		const FVector PushDir = Push.GetSafeNormal();
		if (PushDir.IsZero())
		{
			continue;
		}

		// 残差のうち押された向きの成分だけが未解消の押し出し。端点の押し出しで既に解消していれば 0 以下になる
		const FVector Residual = Dummy.Location - FMath::Lerp(Parent.Location, Child.Location, Dummy.InterBoneAlpha);
		const double Unresolved = Residual | PushDir;
		if (Unresolved <= UE_KINDA_SMALL_NUMBER)
		{
			continue;
		}

		// 区間の長さを超える補正は、長さ復元で回転に変わるだけなので上限にする
		const float SegmentLength = (Child.PoseLocation - Parent.PoseLocation).Size();
		const FVector Correction =
			(PushDir * (Unresolved / FMath::Max(Dummy.InterBoneAlpha, MinAlpha))).GetClampedToMaxSize(SegmentLength);

		// 1 区間に複数のダミーがあるときは、子への補正が最も大きいものを使う
		// （平均すると逆向きの押し出しが打ち消し合い、両方とも貫通したまま残るため）
		FVector& Best = CollisionOnlyDummyCorrectionScratch[Dummy.InterBoneRealChildIndex];
		if (Correction.SizeSquared() > Best.SizeSquared())
		{
			Best = Correction;
			bHasCorrection = true;
		}
	}

	if (!bHasCorrection)
	{
		return;
	}

	for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
	{
		ModifyBones[BoneIndex].Location += CollisionOnlyDummyCorrectionScratch[BoneIndex];
	}
}

void FAnimNode_KawaiiPhysics::RestoreBoneLengthsAndLimits()
{
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		if (!IsAngleLimitTargetBone(Bone))
		{
			continue;
		}

		const FKawaiiPhysicsModifyBone& ParentBone = ModifyBones[GetAngleLimitParentIndex(Bone)];
		AdjustByAngleLimit(Bone, ParentBone);
		AdjustByPlanarConstraint(Bone, ParentBone);
		const float BoneLength = (Bone.PoseLocation - ParentBone.PoseLocation).Size();
		Bone.Location = (Bone.Location - ParentBone.Location).GetSafeNormal() * BoneLength + ParentBone.Location;
	}

	if (bBoneSubdivisionCollisionOnly)
	{
		// 出力回転と次ステップが参照する位置を、復元後の実端点に合わせる。
		for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			if (Bone.bInterBoneDummy &&
				ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex) &&
				ModifyBones.IsValidIndex(Bone.InterBoneRealChildIndex))
			{
				Bone.Location = FMath::Lerp(ModifyBones[Bone.InterBoneRealParentIndex].Location,
				                            ModifyBones[Bone.InterBoneRealChildIndex].Location, Bone.InterBoneAlpha);
			}
		}
	}
}

FTransform FAnimNode_KawaiiPhysics::ResolveExternalForceBoneTransform(
	FComponentSpacePoseContext& Output, const FKawaiiPhysicsModifyBone& Bone,
	const FKawaiiPhysicsModifyBone& ParentBone) const
{
	// dummyは実親ボーンのTransformを使用（親が別dummyでBoneRef空のときのクラッシュ防止）。
	// 非dummyもLODでcompact poseから外れると無効indexになるため両者ガードし、無効時は Identity。
	const FKawaiiPhysicsModifyBone& TransformBone =
		Bone.bDummy
			? (ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex)
				   ? ModifyBones[Bone.InterBoneRealParentIndex]
				   : ParentBone)
			: Bone;
	const FCompactPoseBoneIndex TransformCPI =
		TransformBone.BoneRef.GetCompactPoseIndex(Output.Pose.GetPose().GetBoneContainer());
	if (TransformCPI >= 0)
	{
		return GetBoneTransformInSimSpace(Output, TransformCPI);
	}
	// 無効CompactPose(LOD等) → Identity
	return FTransform::Identity;
}

void FAnimNode_KawaiiPhysics::Simulate(FKawaiiPhysicsModifyBone& Bone,
                                       const FTransform& ComponentTransform,
                                       const float& Exponent, const USkeletalMeshComponent* SkelComp,
                                       FComponentSpacePoseContext& Output)
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_Simulate);

	// コリジョン専用 dummy は全実ボーンの積分後に配置されるため、ここで親にすると前ステップの位置を基準に Stiffness が効き、
	// 何にも当たらない鎖の動きが分割数で変わる。角度制限・長さ復元と同じく実親を基準にする
	const FKawaiiPhysicsModifyBone& ParentBone = ModifyBones[GetAngleLimitParentIndex(Bone)];

	// wind（Output依存）を計算。減衰後の速度に足し込む寄与として ComputeVerletStepVelocity へ渡す。
	FVector WindVelocity = FVector::ZeroVector;
	if (bEnableWind)
	{
		WindVelocity = GetWindVelocity(Output, Bone) * GetEffectiveTargetFramerate();
	}

	// このステップの速度を作る（速度再構成 → damping → +wind → gravity）。
	FVector Velocity = ComputeVerletStepVelocity(Bone, WindVelocity);

	// ユーザー外力に実速度を渡す（gravity の後・位置更新の前）。ApplyToVelocity が InOutVelocity を読む実装もあり得るため実速度に対して呼ぶ。
	for (int i = 0; i < ExternalForces.Num(); ++i)
	{
		if (ExternalForces[i].IsValid())
		{
			if (const auto ExForce = ExternalForces[i].GetMutablePtr<FKawaiiPhysics_ExternalForce>();
				ExForce->bIsEnabled)
			{
				ExForce->ApplyToVelocity(Bone, *this, Output, Velocity);
			}
		}
	}
	for (int i = 0; i < TransientForceStore.Items.Num(); ++i)
	{
		if (TransientForceStore.Items[i].Force.IsValid())
		{
			if (const auto ExForce =
				TransientForceStore.Items[i].Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>())
			{
				if (ExForce->bIsEnabled)
				{
					ExForce->ApplyToVelocity(Bone, *this, Output, Velocity);
				}
			}
		}
	}

	// 速度のぶんだけ位置を進める。
	IntegrateVerletStepPosition(Bone, Velocity);

	// Simple External Force（位置オフセット。Verlet なので次のステップの速度にも残る）
	ApplySimpleExternalForce(Bone);

	// Follow World Movement
	if (SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace
		&& TeleportType != ETeleportType::TeleportPhysics)
	{
		// BaseBoneSpace は Output 依存の空間変換が必要なため、別関数に切り出さずここで実行。
		// Follow Translation
		const FVector SkelCompMoveVectorBBS = bUseBaseBoneStepTransforms
			? BaseBoneStepComponentToCurrent.TransformVector(SkelCompMoveVector)
			: ConvertSimulationSpaceVector(Output, EKawaiiPhysicsSimulationSpace::ComponentSpace,
			                               EKawaiiPhysicsSimulationSpace::BaseBoneSpace, SkelCompMoveVector);
		Bone.Location += SkelCompMoveVectorBBS * (1.0f - Bone.PhysicsSettings.WorldDampingLocation);

		// Follow Rotation
		const FVector PrevLocationCS = (bUseBaseBoneStepTransforms
			? BaseBoneStepPrevToComponent : PrevBaseBoneSpace2ComponentSpace).TransformPosition(Bone.PrevLocation);
		const FVector RotatedLocationCS = SkelCompMoveRotation.RotateVector(PrevLocationCS);
		const FVector RotatedLocationBase = bUseBaseBoneStepTransforms
			? BaseBoneStepComponentToCurrent.TransformPosition(RotatedLocationCS)
			: ConvertSimulationSpaceLocationCached(FSimulationSpaceCache(), CurrentEvalSimSpaceCache, RotatedLocationCS);
		Bone.Location += (RotatedLocationBase - Bone.PrevLocation) * (1.0f - Bone.PhysicsSettings.WorldDampingRotation);
	}
	else
	{
		// ComponentSpace / WorldSpace（BaseBoneSpace 以外）
		ApplyWorldMoveFollowNonBaseBone(Bone);
	}

	// External Force
	// 注: foreach を使うと問題が起きうる（ranged-for 中に配列が変化する）
	for (int i = 0; i < CustomExternalForces.Num(); ++i)
	{
		if (CustomExternalForces[i] && CustomExternalForces[i]->bIsEnabled)
		{
			const FTransform BoneTM = ResolveExternalForceBoneTransform(Output, Bone, ParentBone);
			CustomExternalForces[i]->Apply(*this, Bone.Index, SkelComp, BoneTM);
		}
	}

	for (int i = 0; i < ExternalForces.Num(); ++i)
	{
		if (ExternalForces[i].IsValid())
		{
			if (const auto ExForce = ExternalForces[i].GetMutablePtr<FKawaiiPhysics_ExternalForce>();
				ExForce->bIsEnabled)
			{
				if (ExForce->ExternalForceSpace == EExternalForceSpace::BoneSpace)
				{
					const FTransform BoneTM = ResolveExternalForceBoneTransform(Output, Bone, ParentBone);
					ExForce->Apply(Bone, *this, Output, BoneTM);
				}
				else
				{
					ExForce->Apply(Bone, *this, Output);
				}
			}
		}
	}
	for (int i = 0; i < TransientForceStore.Items.Num(); ++i)
	{
		if (TransientForceStore.Items[i].Force.IsValid())
		{
			if (const auto ExForce =
				TransientForceStore.Items[i].Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>())
			{
				if (ExForce->bIsEnabled)
				{
					if (ExForce->ExternalForceSpace == EExternalForceSpace::BoneSpace)
					{
						const FTransform BoneTM = ResolveExternalForceBoneTransform(Output, Bone, ParentBone);
						ExForce->Apply(Bone, *this, Output, BoneTM);
					}
					else
					{
						ExForce->Apply(Bone, *this, Output);
					}
				}
			}
		}
	}

	// Pull to Pose Location（剛性）
	ApplyStiffnessPull(Bone, ParentBone, Exponent);
}

// ============================================================================
//  物理計算の各ステップ（引数に FComponentSpacePoseContext を取らない）。Simulate() から呼ばれる。
//  注: ここを変更したら、Simulate() 内の wind/ApplyToVelocity の呼び出し位置との整合も確認すること。
// ============================================================================

FVector FAnimNode_KawaiiPhysics::ComputeVerletStepVelocity(FKawaiiPhysicsModifyBone& Bone,
                                                     const FVector& WindVelocity)
{
	// 速度は前ステップ変位を DeltaTimeOld で割って再構成。固定サブステップ時 DeltaTimeOld=FixedDt。
	FVector Velocity = (Bone.Location - Bone.PrevLocation) / FMath::Max(DeltaTimeOld, KINDA_SMALL_NUMBER);
	Bone.PrevLocation = Bone.Location;

	// 毎ステップ生の damping 係数。固定サブステップ経路ではStepDeltaTime一定によりフレームレート依存が解消される。
	// legacy(非サブステップ)経路は後方互換目的で意図的に dt 非正規化のまま（フレームレート依存が残る）。
	Velocity *= (1.0f - Bone.PhysicsSettings.Damping);

	// wind（呼び出し元で計算済み）
	Velocity += WindVelocity;

	// Gravity（wind の直後に適用。位置項を分けることで legacy 互換を保つ）
	const float StepDt = GetStepDeltaTime();
	if (!bUseLegacyGravity)
	{
		// AnimDynamics 風: 加速度を速度へ積分
		Velocity += GravityInSimSpace * StepDt;
	}
	else
	{
		// Legacy gravity: 0.5 * g * dt^2 を位置へ加算
		Bone.Location += 0.5 * GravityInSimSpace * StepDt * StepDt;
	}

	return Velocity;
}

void FAnimNode_KawaiiPhysics::IntegrateVerletStepPosition(FKawaiiPhysicsModifyBone& Bone, const FVector& Velocity)
{
	// 速度から位置を積分
	Bone.Location += Velocity * GetStepDeltaTime();
}

void FAnimNode_KawaiiPhysics::ApplySimpleExternalForce(FKawaiiPhysicsModifyBone& Bone)
{
	// Simple External Force（速度の計算を通さず位置に加えるオフセット。加えた分は次のステップの速度に残る。SimulateModifyBones でキャッシュ済み）。
	// world-move / stiffness と同じ「位置空間の後処理」なので Verlet ステップから分離している。
	if (!SimpleExternalForceInSimSpace.IsNearlyZero())
	{
		Bone.Location += SimpleExternalForceInSimSpace * GetStepDeltaTime();
	}
}

void FAnimNode_KawaiiPhysics::ApplyWorldMoveFollowNonBaseBone(FKawaiiPhysicsModifyBone& Bone)
{
	// Follow World Movement（ComponentSpace/WorldSpace のみ。BaseBoneSpaceは Simulate() で別処理）
	if (SimulationSpace != EKawaiiPhysicsSimulationSpace::WorldSpace
		&& TeleportType != ETeleportType::TeleportPhysics)
	{
		// Follow Translation
		Bone.Location += SkelCompMoveVector * (1.0f - Bone.PhysicsSettings.WorldDampingLocation);

		// Follow Rotation
		Bone.Location += (SkelCompMoveRotation.RotateVector(Bone.PrevLocation) - Bone.PrevLocation)
			* (1.0f - Bone.PhysicsSettings.WorldDampingRotation);
	}
}

void FAnimNode_KawaiiPhysics::ApplyStiffnessPull(FKawaiiPhysicsModifyBone& Bone,
                                                 const FKawaiiPhysicsModifyBone& ParentBone, float Exponent)
{
	// Pull to Pose Location
	const FVector BaseLocation = ParentBone.Location + (Bone.PoseLocation - ParentBone.PoseLocation);
	Bone.Location += (BaseLocation - Bone.Location) *
		(1.0f - FMath::Pow(1.0f - Bone.PhysicsSettings.Stiffness, Exponent));
}

bool FAnimNode_KawaiiPhysics::GetWindSample(const int32 ModifyBoneIndex, FVector& OutWorldDirection,
                                            float& OutSpeed) const
{
	bWindSampleReadThisEvaluation = true;

	// ボーンごとの結果は、問い合わせたときとボーン数が同じ場合だけ使う（LOD やボーン構成の作り直し直後は中心の値）
	if (WindSampleMode == EKawaiiPhysicsWindSampleMode::PerBone &&
		WindSample.BoneSpeeds.Num() == ModifyBones.Num() && WindSample.BoneSpeeds.IsValidIndex(ModifyBoneIndex))
	{
		OutWorldDirection = WindSample.BoneDirections[ModifyBoneIndex];
		OutSpeed = WindSample.BoneSpeeds[ModifyBoneIndex];
		return true;
	}

	if (WindSample.bHasCenterSample)
	{
		OutWorldDirection = WindSample.CenterDirection;
		OutSpeed = WindSample.CenterSpeed;
		return true;
	}

	OutWorldDirection = FVector::ZeroVector;
	OutSpeed = 0.0f;
	return false;
}

bool FAnimNode_KawaiiPhysics::IsWindSampleNeededBySettings() const
{
	if (bEnableWind && WindScale != 0.0f)
	{
		return true;
	}

	for (const FInstancedStruct& ExternalForce : ExternalForces)
	{
		const FKawaiiPhysics_ExternalForce_Wind* Wind = ExternalForce.GetPtr<FKawaiiPhysics_ExternalForce_Wind>();
		if (Wind && Wind->bIsEnabled)
		{
			return true;
		}
	}
	return false;
}

void FAnimNode_KawaiiPhysics::StoreWindSamplePositions(FComponentSpacePoseContext& Output)
{
	// 一時外力の Wind など、設定からは分からない利用も次のフレームで問い合わせられるようにする
	WindSample.bUsedInLastEvaluation = bWindSampleReadThisEvaluation;
	const bool bNeeded = bWindSampleReadThisEvaluation || IsWindSampleNeededBySettings();
	bWindSampleReadThisEvaluation = false;

	WindSample.BoneComponentPositions.Reset();
	WindSample.bHasCenterComponentPosition = false;
	if (!bNeeded || ModifyBones.IsEmpty())
	{
		return;
	}

	const bool bPerBone = WindSampleMode == EKawaiiPhysicsWindSampleMode::PerBone;
	if (bPerBone)
	{
		WindSample.BoneComponentPositions.Reserve(ModifyBones.Num());
	}

	FBox ComponentBounds(ForceInit);
	for (const FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		const FVector ComponentPosition = ConvertSimulationSpaceLocation(
			Output, SimulationSpace, EKawaiiPhysicsSimulationSpace::ComponentSpace, Bone.PoseLocation);
		ComponentBounds += ComponentPosition;
		if (bPerBone)
		{
			WindSample.BoneComponentPositions.Add(ComponentPosition);
		}
	}
	WindSample.CenterComponentPosition = ComponentBounds.GetCenter();
	WindSample.bHasCenterComponentPosition = true;
	WindSample.EvaluatedComponentToWorld = GetSimulationSpaceCacheFor(Output, EKawaiiPhysicsSimulationSpace::WorldSpace).ComponentToTargetSpace;
}

FTransform FAnimNode_KawaiiPhysics::ResolveWindSampleComponentTransform(const USkeletalMeshComponent* SkelComp) const
{
	return SkelComp ? SkelComp->GetComponentTransform() : WindSample.EvaluatedComponentToWorld;
}

FVector FAnimNode_KawaiiPhysics::ComputeWindSampleCenterPosition(const FTransform& ComponentToWorld) const
{
	return WindSample.bHasCenterComponentPosition
		       ? ComponentToWorld.TransformPosition(WindSample.CenterComponentPosition)
		       : ComponentToWorld.GetLocation();
}

bool FAnimNode_KawaiiPhysics::ShouldSampleWindPerBone() const
{
	return WindSampleMode == EKawaiiPhysicsWindSampleMode::PerBone && !WindSample.BoneComponentPositions.IsEmpty() &&
		(WindSample.bUsedInLastEvaluation || IsWindSampleNeededBySettings());
}

FVector FAnimNode_KawaiiPhysics::ComputeWindSampleBonePosition(const FTransform& ComponentToWorld,
                                                               const int32 BoneIndex) const
{
	return ComponentToWorld.TransformPosition(WindSample.BoneComponentPositions[BoneIndex]);
}

void FAnimNode_KawaiiPhysics::SampleWindOnGameThread(const UWorld* World, const USkeletalMeshComponent* SkelComp)
{
	WindSample.BoneDirections.Reset();
	WindSample.BoneSpeeds.Reset();
	WindSample.bHasCenterSample = false;

	const FSceneInterface* Scene = World ? World->Scene : nullptr;
	if (!Scene)
	{
		return;
	}

	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_GetWindVelocity);

	// ノード中心の風は、風を使っていないノードでも毎フレーム 1 回だけ取得する（風源の数だけのループで軽い）。
	// 一時 Wind 外力が追加された最初のフレームや、実行時に bEnableWind を有効にしたフレームにも風の値があるようにするため。
	// ボーンごとの問い合わせ（PerBone）は、風を使うときだけ行う

	float MinGust = 0.0f;
	float MaxGust = 0.0f;

	// 保存した位置はコンポーネント空間なので、今のコンポーネントの変換でワールド位置にする（移動中・評価が飛んだ後も今の位置）
	const FTransform ComponentToWorld = ResolveWindSampleComponentTransform(SkelComp);
	// 初回など、まだ評価で位置を保存していないときはコンポーネントの位置で代用する
	const FVector CenterPosition = ComputeWindSampleCenterPosition(ComponentToWorld);
	Scene->GetWindParameters_GameThread(CenterPosition, WindSample.CenterDirection, WindSample.CenterSpeed,
	                                    MinGust, MaxGust);
	WindSample.bHasCenterSample = true;

	if (!ShouldSampleWindPerBone())
	{
		return;
	}

	const int32 NumBones = WindSample.BoneComponentPositions.Num();
	WindSample.BoneDirections.SetNumUninitialized(NumBones);
	WindSample.BoneSpeeds.SetNumUninitialized(NumBones);
	for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
	{
		Scene->GetWindParameters_GameThread(ComputeWindSampleBonePosition(ComponentToWorld, BoneIndex),
		                                    WindSample.BoneDirections[BoneIndex], WindSample.BoneSpeeds[BoneIndex],
		                                    MinGust, MaxGust);
	}
}

FVector FAnimNode_KawaiiPhysics::GetWindVelocity(FComponentSpacePoseContext& Output,
                                                 const FKawaiiPhysicsModifyBone& Bone) const
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_GetWindVelocity);

	if (WindScale == 0.0f)
	{
		return FVector::ZeroVector;
	}

	// Scene の風源はワーカースレッドから読まない。PreUpdate（GameThread）で取得した値を使う
	FVector WindDirection = FVector::ZeroVector;
	float WindSpeed = 0.0f;
	if (!GetWindSample(Bone.Index, WindDirection, WindSpeed))
	{
		return FVector::ZeroVector;
	}

	WindDirection = bUseBaseBoneStepTransforms
		? BaseBoneStepComponentToCurrent.TransformVector(ConvertSimulationSpaceVector(Output,
			EKawaiiPhysicsSimulationSpace::WorldSpace, EKawaiiPhysicsSimulationSpace::ComponentSpace, WindDirection))
		: ConvertSimulationSpaceVector(Output, EKawaiiPhysicsSimulationSpace::WorldSpace, SimulationSpace, WindDirection);

	// 乱数(gust/cone)はフレーム頭で1回だけサンプルし、サブステップ間で同一値を使う（NumStepsに依存しない＝フレームレート非依存）
	const uint64 CurrentFrame = GFrameCounter;
	if (CachedWindNoiseFrame != CurrentFrame)
	{
		CachedWindNoiseFrame = CurrentFrame;
		// gust: AnimDynamics由来の[0,2)倍率
		CachedWindGustFactor = FMath::FRandRange(0.0f, 2.0f);
		// cone: NoiseAngle内のランダム回転（任意軸×ランダム角）。風向きに適用してノイズを与える
		CachedWindNoiseRotation = (WindDirectionNoiseAngle > 0)
			                          ? FQuat(FMath::VRand(),
			                                  FMath::FRandRange(0.0f, FMath::DegreesToRadians(WindDirectionNoiseAngle)))
			                          : FQuat::Identity;
	}

	if (WindDirectionNoiseAngle > 0)
	{
		WindDirection = CachedWindNoiseRotation.RotateVector(WindDirection);
	}

	const FVector WindVelocity = WindDirection * WindSpeed * WindScale * CachedWindGustFactor;

	return WindVelocity;
}

void FAnimNode_KawaiiPhysics::WarmUp(FComponentSpacePoseContext& Output, const FBoneContainer& BoneContainer,
                                     FTransform& ComponentTransform)
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_WarmUp);

	// サブステップ有効時は各反復がちょうど1固定ステップになるよう DeltaTime=FixedDt とし、SubstepAccumulator（次フレームへ繰り越す端数時間）を退避（warmup分を本来のフレームの時間蓄積に混ぜない）。
	const UKawaiiPhysicsDeveloperSettings* KawaiiSettings = GetDefault<UKawaiiPhysicsDeveloperSettings>();
	const bool bSubstep = KawaiiSettings && KawaiiSettings->bUseFixedSubstepping;
	const float SavedDeltaTime = DeltaTime;
	const float SavedAccumulator = SubstepAccumulator;
	if (SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
	{
		PrevBaseBoneSpace2ComponentSpace = CurrentEvalSimSpaceCache.TargetSpaceToComponent;
	}
	if (bSubstep)
	{
		DeltaTime = 1.0f / GetEffectiveTargetFramerate();
		SubstepAccumulator = 0.0f;
	}

	// warm-up 中は外力の PreApply が 1 回の評価で WarmUpFrames 回走る。共有クロックのような永続的な時間を
	// 持つ外力にそれを知らせ、この区間だけ前進を止めさせる（進めると Publisher より先へ行ってしまう）
	bIsWarmingUp = true;
	for (int32 i = 0; i < WarmUpFrames; ++i)
	{
		SimulateModifyBones(Output, ComponentTransform);
	}
	bIsWarmingUp = false;

	if (bSubstep)
	{
		DeltaTime = SavedDeltaTime;
		SubstepAccumulator = SavedAccumulator;
	}
}

void FAnimNode_KawaiiPhysics::ResetSubstepPoseOffsets(FKawaiiPhysicsModifyBone& Bone)
{
	// bridge の PoseLocation はステップ内でしか押し出しの基準にならないため、押し出しなしから始める
	Bone.LastStepPoseOffset = Bone.bBridgeDummy ? FVector::ZeroVector : Bone.Location - Bone.PoseLocation;
	Bone.PrevStepPoseOffset = Bone.LastStepPoseOffset;
}

void FAnimNode_KawaiiPhysics::ApplyWorldSpaceTeleport(const FTransform& ComponentTransform)
{
	// 直前のシミュレーション位置を運び、各チェーンの根元を現在ポーズへ合わせる。
	// PrevLocation は前ステップの位置なので、移動中のコンポーネントでは形がずれる。
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		const FVector TransformedLocation = ComponentTransform.TransformPosition(
			PreSkelCompTransform.InverseTransformPosition(Bone.Location));
		if (ModifyBones.IsValidIndex(Bone.ParentIndex))
		{
			Bone.PrevStepPoseOffset = ModifyBones[Bone.ParentIndex].PrevStepPoseOffset;
		}
		else if (Bone.bBridgeDummy && ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex))
		{
			Bone.PrevStepPoseOffset = ModifyBones[Bone.InterBoneRealParentIndex].PrevStepPoseOffset;
		}
		else
		{
			Bone.PrevStepPoseOffset = Bone.PoseLocation - TransformedLocation;
		}
		Bone.Location = TransformedLocation + Bone.PrevStepPoseOffset;
		Bone.PrevLocation = Bone.Location;
	}

	// 次フレームの出力補間がテレポート前のオフセットから始まるようにする。
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		Bone.PrevPoseLocation = Bone.PoseLocation;
		Bone.PrevPoseRotation = Bone.PoseRotation;
		Bone.CurrentPoseLocation = Bone.PoseLocation;
		Bone.CurrentPoseRotation = Bone.PoseRotation;
		ResetSubstepPoseOffsets(Bone);
	}
	SubstepAccumulator = 0.0f;
	bSubstepPoseInitialized = bUseFixedSubsteppingCached;
	PreSkelCompTransformConsumeFraction = 1.0f;
}

bool FAnimNode_KawaiiPhysics::RecoverFromNonFiniteState()
{
	// 1つでも非有限なら和も非有限になるので、判定はボーンごとに1回で済む
	const FKawaiiPhysicsModifyBone* InvalidBone = ModifyBones.FindByPredicate([](const FKawaiiPhysicsModifyBone& Bone)
	{
		return (Bone.Location + Bone.PrevLocation + Bone.PoseLocation +
			Bone.PrevStepPoseOffset + Bone.LastStepPoseOffset).ContainsNaN();
	});
	if (!InvalidBone)
	{
		return false;
	}

#if !UE_BUILD_SHIPPING
	KAWAII_LOG_NODE_WARNING_ONCE(bNonFiniteStateWarned, LogKawaiiPhysics,
		TEXT("NaN or Inf got into the simulation (first at bone %s), so all bones restart from the current pose. Check the external forces, physics settings, component transform and input pose. This is logged once per node."),
		*InvalidBone->BoneRef.BoneName.ToString());
#endif

	// NaN は同じステップ内で子・拘束相手・ダミーへ広がるため、一部だけ残さずノード全体を戻す
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		// bridge の PoseLocation はステップ内の位置で上書きされているため、端点のポーズから求め直す
		if (Bone.bBridgeDummy && ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex) &&
			ModifyBones.IsValidIndex(Bone.InterBoneRealChildIndex))
		{
			Bone.PoseLocation = FMath::Lerp(ModifyBones[Bone.InterBoneRealParentIndex].PoseLocation,
			                                ModifyBones[Bone.InterBoneRealChildIndex].PoseLocation, Bone.InterBoneAlpha);
		}
		Bone.Location = Bone.PoseLocation;
		Bone.PrevLocation = Bone.PoseLocation;
		Bone.OutputLocation = Bone.PoseLocation;
		Bone.PrevPoseLocation = Bone.PoseLocation;
		Bone.PrevPoseRotation = Bone.PoseRotation;
		Bone.PrevStepPoseOffset = FVector::ZeroVector;
		Bone.LastStepPoseOffset = FVector::ZeroVector;

		// ポーズ自体が壊れていると、ここから作った拘束長や LOD でカルされたボーンのポーズにも残るため、次の評価で作り直す
		bModifyBonesNeedsReinit |= Bone.PoseLocation.ContainsNaN();
	}

	// 繰り越し中の Component・基準ボーンの移動にも残り得るため、全量破棄する
	PreSkelCompTransformConsumeFraction = 1.0f;
	return true;
}

void FAnimNode_KawaiiPhysics::CaptureSubstepPoseOffsets()
{
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		Bone.PrevStepPoseOffset = Bone.LastStepPoseOffset;
		// LOD で端点がカルされた bridge はこのステップの基準位置を持たない
		Bone.LastStepPoseOffset = (Bone.bBridgeDummy && Bone.bSkipSimulate)
			                          ? FVector::ZeroVector
			                          : Bone.Location - Bone.PoseLocation;
	}
}

void FAnimNode_KawaiiPhysics::UpdateOutputLocations()
{
	// legacy とリセット直後はオフセットが有効でないため、シミュレーション結果をそのまま出力する
	if (!bUseFixedSubsteppingCached || !bSubstepPoseInitialized)
	{
		for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
		{
			Bone.OutputLocation = Bone.Location;
		}
		return;
	}

	// 絶対位置ではなくポーズからのオフセットを補間する。絶対位置だと最新ポーズへ追従する親に対して子が遅れ、ボーンが伸びるため。
	const float OutputAlpha = FMath::Clamp(SubstepAccumulator * GetEffectiveTargetFramerate(), 0.0f, 1.0f);
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		if (Bone.bBridgeDummy)
		{
			// bridge の PoseLocation は最新ポーズで更新されないため、下で端点の出力から求める
			Bone.OutputLocation = Bone.Location;
			continue;
		}

		Bone.OutputLocation = Bone.PoseLocation + FMath::Lerp(Bone.PrevStepPoseOffset, Bone.LastStepPoseOffset, OutputAlpha);

		if (!IsAngleLimitTargetBone(Bone))
		{
			AdjustPlanarCollisionOutput(Bone);
			continue;
		}

		// 線形補間で縮む分のボーン長を、シミュレーションの長さ復元と同じ基準で戻す
		const FKawaiiPhysicsModifyBone& ParentBone = ModifyBones[GetAngleLimitParentIndex(Bone)];
		const float BoneLength = (Bone.PoseLocation - ParentBone.PoseLocation).Size();
		Bone.OutputLocation = (Bone.OutputLocation - ParentBone.OutputLocation).GetSafeNormal() * BoneLength +
			ParentBone.OutputLocation;
		AdjustPlanarCollisionOutput(Bone);
	}

	// 端点から決まるダミーを配置する。どちらも端点より後ろの index にある
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		const bool bCollisionOnlyInterBone = bBoneSubdivisionCollisionOnly && Bone.bInterBoneDummy;
		if ((!bCollisionOnlyInterBone && !Bone.bBridgeDummy) ||
			!ModifyBones.IsValidIndex(Bone.InterBoneRealParentIndex) ||
			!ModifyBones.IsValidIndex(Bone.InterBoneRealChildIndex))
		{
			continue;
		}

		Bone.OutputLocation = FMath::Lerp(ModifyBones[Bone.InterBoneRealParentIndex].OutputLocation,
		                                  ModifyBones[Bone.InterBoneRealChildIndex].OutputLocation,
		                                  Bone.InterBoneAlpha);
		if (Bone.bBridgeDummy)
		{
			// bridge のオフセットは端点間の位置からのコリジョン押し出し量
			Bone.OutputLocation += FMath::Lerp(Bone.PrevStepPoseOffset, Bone.LastStepPoseOffset, OutputAlpha);
		}
		AdjustPlanarCollisionOutput(Bone);
	}
}

void FAnimNode_KawaiiPhysics::ApplySimulateResult(FComponentSpacePoseContext& Output,
                                                  const FBoneContainer& BoneContainer,
                                                  TArray<FBoneTransform>& OutBoneTransforms)
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_ApplySimulateResult);

	UpdateOutputLocations();

	for (int32 i = 0; i < ModifyBones.Num(); ++i)
	{
		FTransform PoseTransform = FTransform(ModifyBones[i].PoseRotation, ModifyBones[i].PoseLocation,
		                                      ModifyBones[i].PoseScale);
		PoseTransform =
			ConvertSimulationSpaceTransform(Output, SimulationSpace, EKawaiiPhysicsSimulationSpace::ComponentSpace,
			                                PoseTransform);
		OutBoneTransforms.Add(FBoneTransform(ModifyBones[i].BoneRef.GetCompactPoseIndex(BoneContainer), PoseTransform));
	}


	for (int32 i = 0; i < ModifyBones.Num(); ++i)
	{
		FKawaiiPhysicsModifyBone& Bone = ModifyBones[i];
		if (!Bone.HasParent())
		{
			continue;
		}

		FKawaiiPhysicsModifyBone& ParentBone = ModifyBones[Bone.ParentIndex];

		if (ParentBone.ChildIndices.Num() <= 1)
		{
			if (ParentBone.BoneRef.BoneIndex >= 0)
			{
				FVector PoseVector = Bone.PoseLocation - ParentBone.PoseLocation;
				FVector SimulateVector = Bone.OutputLocation - ParentBone.OutputLocation;

				if (PoseVector.GetSafeNormal() == SimulateVector.GetSafeNormal())
				{
					continue;
				}

				if (BoneForwardAxis == EBoneForwardAxis::X_Negative || BoneForwardAxis == EBoneForwardAxis::Y_Negative
					|| BoneForwardAxis == EBoneForwardAxis::Z_Negative)
				{
					PoseVector *= -1;
					SimulateVector *= -1;
				}

				FQuat SimulateRotation =
					FQuat::FindBetweenVectors(PoseVector, SimulateVector) * ParentBone.PoseRotation;
				ParentBone.PrevRotation = SimulateRotation;

				SimulateRotation =
					ConvertSimulationSpaceRotation(Output, SimulationSpace,
					                               EKawaiiPhysicsSimulationSpace::ComponentSpace, SimulateRotation);
				OutBoneTransforms[Bone.ParentIndex].Transform.SetRotation(SimulateRotation);
			}
		}

		if (Bone.BoneRef.BoneIndex >= 0 && !Bone.bDummy)
		{
			OutBoneTransforms[i].Transform.SetLocation(
				ConvertSimulationSpaceLocation(Output, SimulationSpace, EKawaiiPhysicsSimulationSpace::ComponentSpace,
				                               Bone.OutputLocation));
		}
	}

	OutBoneTransforms.RemoveAll([](const FBoneTransform& BoneTransform)
	{
		return BoneTransform.BoneIndex < 0;
	});

	// FCSPose<PoseType>::LocalBlendCSBoneTransforms 内のチェック用
	OutBoneTransforms.Sort(FCompareBoneTransformIndex());
}

FVector FAnimNode_KawaiiPhysics::ConvertComponentVectorToSimulationSpace(FComponentSpacePoseContext& Output,
                                                                       const FVector& InVector) const
{
	return bUseBaseBoneStepTransforms
		? BaseBoneStepComponentToCurrent.TransformVector(InVector)
		: ConvertSimulationSpaceVector(Output, EKawaiiPhysicsSimulationSpace::ComponentSpace, SimulationSpace, InVector);
}

FTransform FAnimNode_KawaiiPhysics::GetBoneTransformInSimSpace(FComponentSpacePoseContext& Output,
                                                               const FCompactPoseBoneIndex& BoneIndex) const
{
	const FSimulationSpaceCache CacheFrom = GetSimulationSpaceCacheFor(
		Output, EKawaiiPhysicsSimulationSpace::ComponentSpace);
	const FSimulationSpaceCache CacheTo = GetSimulationSpaceCacheFor(Output, SimulationSpace);
	return ConvertSimulationSpaceTransformCached(CacheFrom, CacheTo, Output.Pose.GetComponentSpaceTransform(BoneIndex));
}

FAnimNode_KawaiiPhysics::FSimulationSpaceCache FAnimNode_KawaiiPhysics::GetSimulationSpaceCacheFor(
	FComponentSpacePoseContext& Output,
	const EKawaiiPhysicsSimulationSpace Space) const
{
	if (Space == EKawaiiPhysicsSimulationSpace::ComponentSpace)
	{
		return FSimulationSpaceCache();
	}
	if (bHasCurrentEvalSimSpaceCache && Space == SimulationSpace)
	{
		return CurrentEvalSimSpaceCache;
	}
	if (bHasCurrentEvalWorldSpaceCache && Space == EKawaiiPhysicsSimulationSpace::WorldSpace)
	{
		return CurrentEvalWorldSpaceCache;
	}

	const UEnum* EnumPtr = StaticEnum<EKawaiiPhysicsSimulationSpace>();
	UE_LOG(LogKawaiiPhysics, Verbose, TEXT("Building Simulation Space Cache for %s"),
	       *EnumPtr->GetNameStringByValue(static_cast<int64>(Space)));
	return BuildSimulationSpaceCache(Output, Space);
}

FTransform FAnimNode_KawaiiPhysics::ConvertSimulationSpaceTransformCached(
	const FSimulationSpaceCache& CacheFrom,
	const FSimulationSpaceCache& CacheTo,
	const FTransform& InTransform) const
{
	FTransform ResultTransform = InTransform;
	ResultTransform = ResultTransform * CacheFrom.TargetSpaceToComponent;
	ResultTransform = ResultTransform * CacheTo.ComponentToTargetSpace;
	return ResultTransform;
}

FVector FAnimNode_KawaiiPhysics::ConvertSimulationSpaceVectorCached(
	const FSimulationSpaceCache& CacheFrom,
	const FSimulationSpaceCache& CacheTo,
	const FVector& InVector) const
{
	FVector ResultVector = InVector;
	ResultVector = CacheFrom.TargetSpaceToComponent.TransformVector(ResultVector);
	ResultVector = CacheTo.ComponentToTargetSpace.TransformVector(ResultVector);
	return ResultVector;
}

FVector FAnimNode_KawaiiPhysics::ConvertSimulationSpaceLocationCached(
	const FSimulationSpaceCache& CacheFrom,
	const FSimulationSpaceCache& CacheTo,
	const FVector& InLocation) const
{
	FVector ResultLocation = InLocation;
	ResultLocation = CacheFrom.TargetSpaceToComponent.TransformPosition(ResultLocation);
	ResultLocation = CacheTo.ComponentToTargetSpace.TransformPosition(ResultLocation);
	return ResultLocation;
}

FQuat FAnimNode_KawaiiPhysics::ConvertSimulationSpaceRotationCached(
	const FSimulationSpaceCache& CacheFrom,
	const FSimulationSpaceCache& CacheTo,
	const FQuat& InRotation) const
{
	FQuat ResultRotation = InRotation;
	ResultRotation = CacheFrom.TargetSpaceToComponent.TransformRotation(ResultRotation);
	ResultRotation = CacheTo.ComponentToTargetSpace.TransformRotation(ResultRotation);
	return ResultRotation;
}

void FAnimNode_KawaiiPhysics::ConvertSimulationSpaceCached(
	const FSimulationSpaceCache& CacheFrom,
	const FSimulationSpaceCache& CacheTo,
	EKawaiiPhysicsSimulationSpace From,
	EKawaiiPhysicsSimulationSpace To)
{
	const bool bPreserveOffsets = bSubstepPoseInitialized && ModifyBones.Num() > 0;
	for (FKawaiiPhysicsModifyBone& Bone : ModifyBones)
	{
		Bone.Location = CacheTo.ComponentToTargetSpace.TransformPosition(
			CacheFrom.TargetSpaceToComponent.TransformPosition(Bone.Location));
		Bone.PrevLocation = CacheTo.ComponentToTargetSpace.TransformPosition(
			CacheFrom.TargetSpaceToComponent.TransformPosition(Bone.PrevLocation));

		Bone.PrevRotation = CacheTo.ComponentToTargetSpace.TransformRotation(
			CacheFrom.TargetSpaceToComponent.TransformRotation(Bone.PrevRotation));
		if (bPreserveOffsets)
		{
			Bone.PrevPoseLocation = ConvertSimulationSpaceLocationCached(CacheFrom, CacheTo,
				Bone.PrevPoseLocation);
			Bone.PrevPoseRotation = ConvertSimulationSpaceRotationCached(CacheFrom, CacheTo,
				Bone.PrevPoseRotation);
			Bone.PrevStepPoseOffset = ConvertSimulationSpaceVectorCached(CacheFrom, CacheTo,
				Bone.PrevStepPoseOffset);
			Bone.LastStepPoseOffset = ConvertSimulationSpaceVectorCached(CacheFrom, CacheTo,
				Bone.LastStepPoseOffset);
		}
	}
	// 有効な前フレームのポーズ目標と出力履歴は新空間で保持する。無効なら次の評価で現在値から取り直す
	bSubstepPoseInitialized = bPreserveOffsets;
}

FTransform FAnimNode_KawaiiPhysics::ConvertSimulationSpaceTransform(FComponentSpacePoseContext& Output,
                                                                    const EKawaiiPhysicsSimulationSpace From,
                                                                    const EKawaiiPhysicsSimulationSpace To,
                                                                    const FTransform& InTransform) const
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_ConvertSimulationSpaceTransform);
	if (From == To)
	{
		return InTransform;
	}

	const FSimulationSpaceCache CacheFrom = GetSimulationSpaceCacheFor(Output, From);
	const FSimulationSpaceCache CacheTo = GetSimulationSpaceCacheFor(Output, To);
	return ConvertSimulationSpaceTransformCached(CacheFrom, CacheTo, InTransform);
}

FVector FAnimNode_KawaiiPhysics::ConvertSimulationSpaceVector(FComponentSpacePoseContext& Output,
                                                              const EKawaiiPhysicsSimulationSpace From,
                                                              const EKawaiiPhysicsSimulationSpace To,
                                                              const FVector& InVector) const
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_ConvertSimulationSpaceVector);
	if (From == To)
	{
		return InVector;
	}

	const FSimulationSpaceCache CacheFrom = GetSimulationSpaceCacheFor(Output, From);
	const FSimulationSpaceCache CacheTo = GetSimulationSpaceCacheFor(Output, To);
	return ConvertSimulationSpaceVectorCached(CacheFrom, CacheTo, InVector);
}

FVector FAnimNode_KawaiiPhysics::ConvertSimulationSpaceLocation(FComponentSpacePoseContext& Output,
                                                                const EKawaiiPhysicsSimulationSpace From,
                                                                const EKawaiiPhysicsSimulationSpace To,
                                                                const FVector& InLocation) const
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_ConvertSimulationSpaceLocation);
	if (From == To)
	{
		return InLocation;
	}

	const FSimulationSpaceCache CacheFrom = GetSimulationSpaceCacheFor(Output, From);
	const FSimulationSpaceCache CacheTo = GetSimulationSpaceCacheFor(Output, To);
	return ConvertSimulationSpaceLocationCached(CacheFrom, CacheTo, InLocation);
}

FQuat FAnimNode_KawaiiPhysics::ConvertSimulationSpaceRotation(FComponentSpacePoseContext& Output,
                                                              const EKawaiiPhysicsSimulationSpace From,
                                                              const EKawaiiPhysicsSimulationSpace To,
                                                              const FQuat& InRotation) const
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_ConvertSimulationSpaceRotation);
	if (From == To)
	{
		return InRotation;
	}

	const FSimulationSpaceCache CacheFrom = GetSimulationSpaceCacheFor(Output, From);
	const FSimulationSpaceCache CacheTo = GetSimulationSpaceCacheFor(Output, To);
	return ConvertSimulationSpaceRotationCached(CacheFrom, CacheTo, InRotation);
}

void FAnimNode_KawaiiPhysics::ConvertSimulationSpace(FComponentSpacePoseContext& Output,
                                                     const EKawaiiPhysicsSimulationSpace From,
                                                     const EKawaiiPhysicsSimulationSpace To)
{
	SCOPE_CYCLE_COUNTER(STAT_KawaiiPhysics_ConvertSimulationSpace);
	if (From == To)
	{
		return;
	}

	const FSimulationSpaceCache CacheFrom = GetSimulationSpaceCacheFor(Output, From);
	const FSimulationSpaceCache CacheTo = GetSimulationSpaceCacheFor(Output, To);
	ConvertSimulationSpaceCached(CacheFrom, CacheTo, From, To);
}

FAnimNode_KawaiiPhysics::FSimulationSpaceCache FAnimNode_KawaiiPhysics::BuildSimulationSpaceCache(
	FComponentSpacePoseContext& Output,
	const EKawaiiPhysicsSimulationSpace SimulationSpaceForCache) const
{
	FSimulationSpaceCache Cache;

	switch (SimulationSpaceForCache)
	{
	default:
	case EKawaiiPhysicsSimulationSpace::ComponentSpace:
		Cache.ComponentToTargetSpace = FTransform::Identity;
		Cache.TargetSpaceToComponent = FTransform::Identity;
		break;

	case EKawaiiPhysicsSimulationSpace::WorldSpace:
		{
			const FTransform& ComponentToWorld = Output.AnimInstanceProxy->GetComponentTransform();
			Cache.ComponentToTargetSpace = ComponentToWorld; // Component -> World
			Cache.TargetSpaceToComponent = ComponentToWorld.Inverse(); // World -> Component
		}
		break;

	case EKawaiiPhysicsSimulationSpace::BaseBoneSpace:

		if (SimulationBaseBone.IsValidToEvaluate(Output.Pose.GetPose().GetBoneContainer()))
		{
			const FCompactPoseBoneIndex BaseBoneIndex =
				SimulationBaseBone.GetCompactPoseIndex(Output.Pose.GetPose().GetBoneContainer());
			// LODでbase boneがcompact poseから外れるとindexが無効化するためガード（他箇所と同形、無効時はIdentityのまま）
			if (BaseBoneIndex >= 0)
			{
				Cache.TargetSpaceToComponent =
					Output.Pose.GetComponentSpaceTransform(BaseBoneIndex); // Base -> Component
				Cache.ComponentToTargetSpace = Cache.TargetSpaceToComponent.Inverse(); // Component -> Base
			}
		}
		break;
	}

	return Cache;
}
