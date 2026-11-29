// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimNode_KawaiiPhysicsSharedPublisher.h"
#include "Animation/AnimInstanceProxy.h"
#include "ExternalForces/KawaiiPhysicsExternalForce_ProceduralWind.h"
#include "GameplayTagContainer.h"
#include "KawaiiPhysicsNodeFixture.h"

namespace KawaiiPhysicsTransientGustFixture
{

inline constexpr float FrameDt = 1.0f / 60.0f;
inline constexpr float GustStrength = 10.0f;
inline constexpr float GustTotalTime = 0.5f;
inline constexpr float GustHoldTime = 0.1f;
// 突風が終わってから一時外力を片付けるまでの猶予
inline constexpr float CleanupMargin = 0.2f;
// 時刻の丸めと、Publisher から消費側へ届くまでの遅れの分
inline constexpr int32 ExtraFrames = 5;

// ceil は float の丸めで 1 フレーム増減し得るので、どちらでも ExtraFrames の内側に収まる
inline int32 ComputeFrameCount(const float Seconds)
{
	return FMath::CeilToInt(Seconds / FrameDt);
}

inline int32 GetGustDeadlineFrames()
{
	return ComputeFrameCount(GustTotalTime + CleanupMargin) + ExtraFrames;
}

// 突風の合計時間の 10 倍以上、かつ 5 秒以上
inline int32 GetLongWaitFrames()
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

struct FScenarioOptions
{
	EKawaiiPhysicsProceduralWindSource WindSource = EKawaiiPhysicsProceduralWindSource::Local;
	// Publisher と、WindSource が Local 以外の消費側が使う Tag
	FGameplayTag SharedTag;
	// 最初のフレームから Publisher を動かすか
	bool bRunPublisher = false;
	TArray<KawaiiPhysicsNodeFixture::FCVarOverride> ConsoleVariables;
};

// Publisher の PreUpdate → Update_AnyThread と、ノードの PreUpdate → UpdateInternal → Evaluate を同じ時刻で 1 フレームずつ進める
struct FScenario
{
	KawaiiPhysicsNodeFixture::FFixture NodeFixture;
	FAnimNode_KawaiiPhysicsSharedPublisher Publisher;
	bool bRunPublisher;
	// 別 AnimBlueprint の Publisher が、消費側より後に評価される順序にするか
	bool bUpdatePublisherAfterNode = false;
	double GameTime = 0.0;
	// 突風を要求してから評価したフレーム数
	int32 GustFrame = 0;
	int32 FirstEmptyFrame = INDEX_NONE;
	float PeakGust = 0.0f;

	static KawaiiPhysicsNodeFixture::FOptions MakeOptions(const FScenarioOptions& ScenarioOptions)
	{
		KawaiiPhysicsNodeFixture::FOptions Result;
		Result.Bones = KawaiiPhysicsNodeFixture::BuildVerticalChain(2);
		Result.FrameDt = FrameDt;
		Result.bPreUpdateEveryFrame = true;
		Result.ConsoleVariables = ScenarioOptions.ConsoleVariables;
		Result.ConfigureNode = [ScenarioOptions](FAnimNode_KawaiiPhysics& AnimNode)
		{
			AnimNode.RootBone.BoneName = TEXT("root");
			AnimNode.WarmUpFrames = 0;
			AnimNode.Gravity = FVector::ZeroVector;
			auto& SourceWind =
				KawaiiPhysicsNodeFixture::AddExternalForce<FKawaiiPhysics_ExternalForce_ProceduralWind>(AnimNode);
			SourceWind.WindDirection = FVector::ForwardVector;
			if (ScenarioOptions.WindSource != EKawaiiPhysicsProceduralWindSource::Local)
			{
				SourceWind.WindSource = ScenarioOptions.WindSource;
				SourceWind.SharedWindTag = ScenarioOptions.SharedTag;
			}
		};
		return Result;
	}

	explicit FScenario(const FScenarioOptions& ScenarioOptions)
		: NodeFixture(MakeOptions(ScenarioOptions))
		, bRunPublisher(ScenarioOptions.bRunPublisher)
	{
		Publisher.SharedGroupTag = ScenarioOptions.SharedTag;
		Publisher.SharedWind.WindDirection = FVector::ForwardVector;
		Publisher.SharedWind.EnsureRuntimeState();
	}

	FKawaiiPhysics_ExternalForce_ProceduralWind* GetSourceWind()
	{
		return NodeFixture.Node.ExternalForces[0].GetMutablePtr<FKawaiiPhysics_ExternalForce_ProceduralWind>();
	}

	void UpdatePublisher()
	{
		Publisher.PreUpdate(NodeFixture.Anim);
		FAnimInstanceProxy PublisherProxy(NodeFixture.Anim);
		FAnimationUpdateContext Context(&PublisherProxy, FrameDt);
		Publisher.Update_AnyThread(Context);
	}

	void StepFrame()
	{
		// 期限切れの判定は GFrameCounter を見るので、実際と同じく 1 フレームに 1 つ進める
		++GFrameCounter;
		GameTime += FrameDt;
		NodeFixture.World->TimeSeconds = GameTime;
		if (bRunPublisher && !bUpdatePublisherAfterNode)
		{
			UpdatePublisher();
		}
		NodeFixture.EvaluateFrame();
		if (bRunPublisher && bUpdatePublisherAfterNode)
		{
			UpdatePublisher();
		}
	}

	void StepFrames(const int32 FrameCount)
	{
		for (int32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			StepFrame();
		}
	}

	// コンポーネント一括の突風 API と同じ引数（全ての風を継承・方向も継承）でキューに積む
	int64 RequestGust(const float RiseTime, const bool bRealTime)
	{
		GustFrame = 0;
		FirstEmptyFrame = INDEX_NONE;
		PeakGust = 0.0f;
		return NodeFixture.Node.RequestTransientGust(GustStrength, RiseTime,
			GustTotalTime - GustHoldTime - RiseTime, FVector::ZeroVector,
			FAnimNode_KawaiiPhysics::TransientGustInheritAllWinds, GustHoldTime,
			FAnimNode_KawaiiPhysics::GenerateTransientHandleId(), bRealTime);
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

}

#endif
