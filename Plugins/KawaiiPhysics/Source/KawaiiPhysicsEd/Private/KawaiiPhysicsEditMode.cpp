// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#include "KawaiiPhysicsEditMode.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "DynamicMeshBuilder.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Engine/Engine.h"
#include "IPersonaPreviewScene.h"
#include "KawaiiPhysics.h"
#include "KawaiiPhysicsAngleLimit.h"
#include "KawaiiPhysicsEditorSettings.h"
#include "ExternalForces/KawaiiPhysicsExternalForce.h"
#include "KawaiiPhysicsLimitsDataAsset.h"
#include "KawaiiPhysicsSyncBonePreview.h"
#include "ScopedTransaction.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "Animation/DebugSkelMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"

#define LOCTEXT_NAMESPACE "KawaiiPhysicsEditMode"
DEFINE_LOG_CATEGORY(LogKawaiiPhysics);

struct HKawaiiPhysicsHitProxy : HHitProxy
{
	DECLARE_HIT_PROXY()

	HKawaiiPhysicsHitProxy(ECollisionLimitType InType, int32 InIndex,
	                       ECollisionSourceType InSourceType = ECollisionSourceType::AnimNode)
		: HHitProxy(HPP_Wireframe)
		  , CollisionType(InType)
		  , CollisionIndex(InIndex)
		  , SourceType(InSourceType)
	{
	}

	virtual EMouseCursor::Type GetMouseCursor() override
	{
		return EMouseCursor::Crosshairs;
	}

	ECollisionLimitType CollisionType;
	int32 CollisionIndex;
	ECollisionSourceType SourceType = ECollisionSourceType::AnimNode;
};

IMPLEMENT_HIT_PROXY(HKawaiiPhysicsHitProxy, HHitProxy);

namespace KawaiiPhysicsEditModePrivate
{
	// 色と不透明度の両方をパラメータで変えられるエンジンのマテリアル
	const TCHAR* CollisionMaterialPath = TEXT("/Engine/EditorMaterials/PhAT_ElemSelectedMaterial.PhAT_ElemSelectedMaterial");
	const FName CollisionMaterialColorName(TEXT("SelectionColor"));
	const FName CollisionMaterialOpacityName(TEXT("Opacity"));

	constexpr float PlanarLimitHalfSize = 200.0f;

	// 回転体の断面点。NormalRadius / NormalZ は断面内の法線（半径方向・Z 成分）
	struct FTaperedCapsuleProfilePoint
	{
		float Radius = 0.0f;
		float Z = 0.0f;
		float NormalRadius = 0.0f;
		float NormalZ = 1.0f;
	};

	// Runtime solver の形状（+Z 側 Radius0 半球 → 両端の赤道を結ぶ円錐台 → -Z 側 Radius1 半球）を +Z 極から順に並べる
	void BuildTaperedCapsuleSolverProfile(float Radius0, float Radius1, float Length,
	                                      TArray<FTaperedCapsuleProfilePoint>& OutProfile)
	{
		constexpr int32 CapSegments = 6;
		OutProfile.Reset(2 * CapSegments + 2);

		const float HalfLength = Length * 0.5f;
		// +Z 側 Radius0 半球（極 → 赤道の手前）
		for (int32 Index = 0; Index < CapSegments; ++Index)
		{
			const float Angle = HALF_PI * static_cast<float>(Index) / static_cast<float>(CapSegments);
			OutProfile.Add({Radius0 * FMath::Sin(Angle), HalfLength + Radius0 * FMath::Cos(Angle),
			                FMath::Sin(Angle), FMath::Cos(Angle)});
		}

		// 側面: 両端の赤道を結ぶ円錐台（solver の LERP 半径と一致）。赤道の 2 点には側面の法線を持たせる
		const FVector2f SideNormal = Length > KINDA_SMALL_NUMBER
			? FVector2f(1.0f, (Radius1 - Radius0) / Length).GetSafeNormal()
			: FVector2f(1.0f, 0.0f);
		OutProfile.Add({Radius0, HalfLength, SideNormal.X, SideNormal.Y});
		OutProfile.Add({Radius1, -HalfLength, SideNormal.X, SideNormal.Y});

		// -Z 側 Radius1 半球（赤道の直後 → 極）
		for (int32 Index = 1; Index <= CapSegments; ++Index)
		{
			const float Angle = HALF_PI + HALF_PI * static_cast<float>(Index) / static_cast<float>(CapSegments);
			OutProfile.Add({Radius1 * FMath::Sin(Angle), -HalfLength + Radius1 * FMath::Cos(Angle),
			                FMath::Sin(Angle), FMath::Cos(Angle)});
		}
	}

	FLinearColor GetLimitAxisColor(const EAxis::Type Axis)
	{
		switch (Axis)
		{
		case EAxis::Y:
			return FLinearColor::Green;
		case EAxis::Z:
			return FLinearColor::Blue;
		default:
			return FLinearColor::Red;
		}
	}

	// solver と同じ境界計算から扇形を組む。ヒンジでは境界が線になり、平らな扇形として描かれる
	// 回転軸は UE の軸色で描き、許容範囲の端に同じ色の点を置く。+ 側は大きな点、- 側は小さな点で回転の向きを示す
	// 全方向へ動ける設定は境界が真逆の1点へ潰れるため、扇形の代わりに球で示す
	void DrawPerAxisLimitShape(FPrimitiveDrawInterface* PDI, const FTransform& ApexToPreview,
	                           const FQuat& ParentPoseRotation, const FVector& PoseDirection, const float Length,
	                           const FKawaiiPhysicsPerAxisLimitAngle& Limit, const EBoneForwardAxis ForwardAxis)
	{
		using namespace KawaiiPhysics::AngleLimit;

		constexpr int32 NumSegments = 48;
		constexpr float AxisLineLengthRate = 0.5f;
		constexpr float AxisLineThickness = 0.2f;
		constexpr float MaxLimitPointSize = 8.0f;
		constexpr float MinLimitPointSize = 4.0f;

		const FSwingFrame Frame = MakeSwingFrame(ParentPoseRotation, ForwardAxis, PoseDirection);
		const FSwingLimit SwingLimit = MakeSwingLimit(Limit, ForwardAxis);

		if (IsUnlimited(SwingLimit))
		{
			DrawWireSphere(PDI, ApexToPreview.GetLocation(), FLinearColor::White, Length, NumSegments, SDPG_Foreground);
		}
		else
		{
			const FVector3f TangentX(Frame.AxisA);
			const FVector3f TangentY(Frame.AxisB);

			FDynamicMeshBuilder MeshBuilder(PDI->View->GetFeatureLevel());
			MeshBuilder.ReserveVertices(NumSegments + 1);
			MeshBuilder.ReserveTriangles(NumSegments);
			MeshBuilder.AddVertex(FVector3f::ZeroVector, FVector2f::ZeroVector, TangentX, TangentY,
			                      FVector3f(PoseDirection), FColor::White);

			TArray<FVector, TInlineAllocator<NumSegments>> Boundary;
			for (int32 Index = 0; Index < NumSegments; ++Index)
			{
				const FVector2f Swing = EvaluateLimitBoundary(SwingLimit, static_cast<float>(Index) / NumSegments);
				const FVector Direction = ComposeSwing(Frame, PoseDirection, Swing);
				Boundary.Add(Direction * Length);
				MeshBuilder.AddVertex(FVector3f(Boundary.Last()), FVector2f::UnitVector, TangentX, TangentY,
				                      FVector3f(Direction), FColor::White);
			}

			for (int32 Index = 0; Index < NumSegments; ++Index)
			{
				MeshBuilder.AddTriangle(0, Index + 1, (Index + 1) % NumSegments + 1);
			}
			MeshBuilder.Draw(PDI, ApexToPreview.ToMatrixWithScale(),
			                 GEngine->ConstraintLimitMaterialPrismatic->GetRenderProxy(), SDPG_World, true, false);

			for (int32 Index = 0; Index < NumSegments; ++Index)
			{
				PDI->DrawLine(ApexToPreview.TransformPosition(Boundary[Index]),
				              ApexToPreview.TransformPosition(Boundary[(Index + 1) % NumSegments]),
				              FLinearColor::White, SDPG_Foreground);
			}
		}

		const auto DrawActiveAxis = [&](const EAxis::Type Axis, const FVector& RotationAxis, const float Min,
		                                const float Max, const FVector2f& SwingDirection)
		{
			if (Max <= Min)
			{
				return; // ロックされた軸は回らないので描かない
			}

			const FLinearColor Color = GetLimitAxisColor(Axis);
			const FVector AxisOffset = RotationAxis * Length * AxisLineLengthRate;
			PDI->DrawLine(ApexToPreview.TransformPosition(-AxisOffset), ApexToPreview.TransformPosition(AxisOffset),
			              Color, SDPG_Foreground, AxisLineThickness);

			const auto DrawLimitPoint = [&](const float Angle, const float PointSize)
			{
				const FVector Direction = ComposeSwing(Frame, PoseDirection, SwingDirection * Angle);
				PDI->DrawPoint(ApexToPreview.TransformPosition(Direction * Length), Color, PointSize, SDPG_Foreground);
			};

			if (Max > 0.0f)
			{
				DrawLimitPoint(Max, MaxLimitPointSize);
			}
			if (Min < 0.0f)
			{
				DrawLimitPoint(Min, MinLimitPointSize);
			}
		};

		EAxis::Type AxisA;
		EAxis::Type AxisB;
		GetSwingAxes(ForwardAxis, AxisA, AxisB);
		DrawActiveAxis(AxisA, Frame.AxisA, SwingLimit.MinA, SwingLimit.MaxA, FVector2f(1.0f, 0.0f));
		DrawActiveAxis(AxisB, Frame.AxisB, SwingLimit.MinB, SwingLimit.MaxB, FVector2f(0.0f, 1.0f));
	}

	// FKTaperedCapsuleElem の描画は 2 球の接線 hull で、solver の LERP 近似より側面が太く見える。
	// Edit Mode の表示を実際の衝突形状と一致させるため、solver と同じプロファイルから独自メッシュを組む
	void DrawTaperedCapsuleSolverShape(FPrimitiveDrawInterface* PDI, FVector Location,
	                                   const FQuat& Rotation, float Radius0, float Radius1, float Length,
	                                   const FMaterialRenderProxy* MaterialProxy, const FHitProxyId HitProxyId,
	                                   const FKawaiiPhysicsCollisionDrawStyle& Style)
	{
		// FTaperedCapsuleLimit::UsesSphereFallback と同条件。一方の端球が他方を包含する場合は大きい端球（Length 0）として描く
		if (Length <= FMath::Abs(Radius0 - Radius1) + KINDA_SMALL_NUMBER)
		{
			const float SphereRadius = FMath::Max(Radius0, Radius1);
			const float Direction = Radius0 >= Radius1 ? 1.0f : -1.0f;
			Location += Rotation.GetAxisZ() * Length * 0.5f * Direction;
			Radius0 = SphereRadius;
			Radius1 = SphereRadius;
			Length = 0.0f;
		}

		// プロファイルを Z 軸まわりに回して solid mesh を構築
		constexpr int32 NumSides = 24;
		TArray<FTaperedCapsuleProfilePoint> Profile;
		BuildTaperedCapsuleSolverProfile(Radius0, Radius1, Length, Profile);

		FDynamicMeshBuilder MeshBuilder(PDI->View->GetFeatureLevel());
		MeshBuilder.ReserveVertices(Profile.Num() * NumSides);
		MeshBuilder.ReserveTriangles((Profile.Num() - 1) * NumSides * 2);

		for (int32 ProfileIndex = 0; ProfileIndex < Profile.Num(); ++ProfileIndex)
		{
			const FTaperedCapsuleProfilePoint& Point = Profile[ProfileIndex];
			for (int32 SideIndex = 0; SideIndex < NumSides; ++SideIndex)
			{
				const float Angle = 2.0f * PI * static_cast<float>(SideIndex) / static_cast<float>(NumSides);
				const float CosAngle = FMath::Cos(Angle);
				const float SinAngle = FMath::Sin(Angle);
				const FVector3f Position(Point.Radius * CosAngle, Point.Radius * SinAngle, Point.Z);
				const FVector3f Tangent(-SinAngle, CosAngle, 0.0f);
				const FVector3f Normal(Point.NormalRadius * CosAngle, Point.NormalRadius * SinAngle, Point.NormalZ);
				const FVector3f TangentY = FVector3f::CrossProduct(Normal, Tangent);
				MeshBuilder.AddVertex(Position, FVector2f(
					static_cast<float>(SideIndex) / static_cast<float>(NumSides),
					static_cast<float>(ProfileIndex) / static_cast<float>(Profile.Num() - 1)),
					Tangent, TangentY, Normal, FColor::White);
			}
		}

		for (int32 ProfileIndex = 0; ProfileIndex + 1 < Profile.Num(); ++ProfileIndex)
		{
			for (int32 SideIndex = 0; SideIndex < NumSides; ++SideIndex)
			{
				const int32 NextSide = (SideIndex + 1) % NumSides;
				const int32 Top0 = ProfileIndex * NumSides + SideIndex;
				const int32 Top1 = ProfileIndex * NumSides + NextSide;
				const int32 Bottom0 = (ProfileIndex + 1) * NumSides + SideIndex;
				const int32 Bottom1 = (ProfileIndex + 1) * NumSides + NextSide;
				MeshBuilder.AddTriangle(Top0, Bottom0, Top1);
				MeshBuilder.AddTriangle(Top1, Bottom0, Bottom1);
			}
		}

		const FTransform ShapeTransform(Rotation, Location);
		MeshBuilder.Draw(PDI, ShapeTransform.ToMatrixWithScale(), MaterialProxy, SDPG_World,
		                 false, true, HitProxyId);

		if (!Style.bDrawBorder)
		{
			return;
		}

		// ワイヤ: 緯線リング
		for (int32 ProfileIndex = 0; ProfileIndex < Profile.Num(); ++ProfileIndex)
		{
			const FTaperedCapsuleProfilePoint& Point = Profile[ProfileIndex];
			for (int32 SideIndex = 0; SideIndex < NumSides; ++SideIndex)
			{
				const int32 NextSide = (SideIndex + 1) % NumSides;
				const float Angle0 = 2.0f * PI * static_cast<float>(SideIndex) / static_cast<float>(NumSides);
				const float Angle1 = 2.0f * PI * static_cast<float>(NextSide) / static_cast<float>(NumSides);
				const FVector Local0(Point.Radius * FMath::Cos(Angle0), Point.Radius * FMath::Sin(Angle0), Point.Z);
				const FVector Local1(Point.Radius * FMath::Cos(Angle1), Point.Radius * FMath::Sin(Angle1), Point.Z);
				PDI->DrawLine(ShapeTransform.TransformPosition(Local0), ShapeTransform.TransformPosition(Local1),
				              Style.BorderColor, SDPG_World, Style.BorderThickness);
			}
		}

		// ワイヤ: 90° ごとの経線
		for (int32 SideIndex = 0; SideIndex < NumSides; SideIndex += NumSides / 4)
		{
			const float Angle = 2.0f * PI * static_cast<float>(SideIndex) / static_cast<float>(NumSides);
			for (int32 ProfileIndex = 0; ProfileIndex + 1 < Profile.Num(); ++ProfileIndex)
			{
				const FTaperedCapsuleProfilePoint& Point0 = Profile[ProfileIndex];
				const FTaperedCapsuleProfilePoint& Point1 = Profile[ProfileIndex + 1];
				const FVector Local0(Point0.Radius * FMath::Cos(Angle), Point0.Radius * FMath::Sin(Angle), Point0.Z);
				const FVector Local1(Point1.Radius * FMath::Cos(Angle), Point1.Radius * FMath::Sin(Angle), Point1.Z);
				PDI->DrawLine(ShapeTransform.TransformPosition(Local0), ShapeTransform.TransformPosition(Local1),
				              Style.BorderColor, SDPG_World, Style.BorderThickness);
			}
		}
	}

	void DrawPlanarLimitShape(FPrimitiveDrawInterface* PDI, const FMatrix& PlaneToWorld,
	                          const FMaterialRenderProxy* MaterialProxy)
	{
		// ヒットテストは GetCollisionMaterialProxy と同じ理由で従来の描画のままにする
		if (PDI->IsHitTesting())
		{
			DrawPlane10x10(PDI, PlaneToWorld, PlanarLimitHalfSize, FVector2D(0.0f, 0.0f), FVector2D(1.0f, 1.0f),
			               MaterialProxy, SDPG_World);
			return;
		}

		// コリジョンのマテリアルは片面なので、裏からも見えるようカリングを切った板で描く
		// 法線をカメラ側へ向け、両面マテリアルと同じく裏から見ても同じ陰影にする
		const bool bViewFromBack = FVector::DotProduct(PDI->View->ViewLocation - PlaneToWorld.GetOrigin(),
		                                               PlaneToWorld.GetUnitAxis(EAxis::Z)) < 0.0;
		const FVector3f TangentX(1.0f, 0.0f, 0.0f);
		const FVector3f TangentY(0.0f, 1.0f, 0.0f);
		const FVector3f Normal(0.0f, 0.0f, bViewFromBack ? -1.0f : 1.0f);

		FDynamicMeshBuilder MeshBuilder(PDI->View->GetFeatureLevel());
		MeshBuilder.AddVertex(FVector3f(-PlanarLimitHalfSize, -PlanarLimitHalfSize, 0.0f), FVector2f(0.0f, 0.0f),
		                      TangentX, TangentY, Normal, FColor::White);
		MeshBuilder.AddVertex(FVector3f(-PlanarLimitHalfSize, PlanarLimitHalfSize, 0.0f), FVector2f(0.0f, 1.0f),
		                      TangentX, TangentY, Normal, FColor::White);
		MeshBuilder.AddVertex(FVector3f(PlanarLimitHalfSize, PlanarLimitHalfSize, 0.0f), FVector2f(1.0f, 1.0f),
		                      TangentX, TangentY, Normal, FColor::White);
		MeshBuilder.AddVertex(FVector3f(PlanarLimitHalfSize, -PlanarLimitHalfSize, 0.0f), FVector2f(1.0f, 0.0f),
		                      TangentX, TangentY, Normal, FColor::White);
		MeshBuilder.AddTriangle(0, 1, 2);
		MeshBuilder.AddTriangle(0, 2, 3);
		MeshBuilder.Draw(PDI, PlaneToWorld, MaterialProxy, SDPG_World, true, false);
	}
} // namespace KawaiiPhysicsEditModePrivate


FKawaiiPhysicsEditMode::FKawaiiPhysicsEditMode()
	: RuntimeNode(nullptr)
	  , GraphNode(nullptr)
	  , SelectCollisionSourceType(ECollisionSourceType::AnimNode)
	  , CurWidgetMode(UE_WIDGET::EWidgetMode::WM_Translate)
{
}

void FKawaiiPhysicsEditMode::EnterMode(UAnimGraphNode_Base* InEditorNode, FAnimNode_Base* InRuntimeNode)
{
	// 複数ノード選択時、エンジンはノードの数だけEnterModeを呼ぶがExitModeは1回しか呼ばない。
	// 前のノードへのbindを残すと、後でそのノードやアセットの変更通知が来たときに無効なポインタを参照するため、先に外す。
	UnbindDelegates();

	RuntimeNode = static_cast<FAnimNode_KawaiiPhysics*>(InRuntimeNode);
	GraphNode = CastChecked<UAnimGraphNode_KawaiiPhysics>(InEditorNode);


	// for Sync DetailPanel
	GraphNode->Node.SphericalLimitsData = RuntimeNode->SphericalLimitsData;
	GraphNode->Node.CapsuleLimitsData = RuntimeNode->CapsuleLimitsData;
	GraphNode->Node.TaperedCapsuleLimitsData = RuntimeNode->TaperedCapsuleLimitsData;
	GraphNode->Node.BoxLimitsData = RuntimeNode->BoxLimitsData;
	GraphNode->Node.PlanarLimitsData = RuntimeNode->PlanarLimitsData;
	GraphNode->Node.BoneConstraintsData = RuntimeNode->BoneConstraintsData;
	GraphNode->Node.MergedBoneConstraints = RuntimeNode->MergedBoneConstraints;

	// SyncBone：プレビュー用の値だけを写す。実行時は無効なターゲットを取り除いているので、
	// 配列をまるごと写すと選択しただけでユーザーの設定が消える
	KawaiiPhysicsSyncBonePreview::CopyPreviewValues(GraphNode->Node.SyncBones, RuntimeNode->SyncBones);

	NodePropertyDelegateHandle = GraphNode->OnNodePropertyChanged().AddSP(
		this, &FKawaiiPhysicsEditMode::OnExternalNodePropertyChange);
	BoundGraphNode = GraphNode;
	RebindLimitsDataAsset(RuntimeNode->LimitsDataAsset);

	UMaterialInterface* BaseCollisionMaterial = LoadObject<UMaterialInterface>(
		nullptr, KawaiiPhysicsEditModePrivate::CollisionMaterialPath, nullptr, LOAD_None, nullptr);
	CollisionMaterials.Reset();
	for (const ECollisionLimitType LimitType : {
		     ECollisionLimitType::Spherical, ECollisionLimitType::Capsule, ECollisionLimitType::TaperedCapsule,
		     ECollisionLimitType::Box, ECollisionLimitType::Planar
	     })
	{
		for (const ECollisionSourceType SourceType : {
			     ECollisionSourceType::AnimNode, ECollisionSourceType::DataAsset, ECollisionSourceType::PhysicsAsset,
			     ECollisionSourceType::Mirror
		     })
		{
			CollisionMaterials.Add(FCollisionMaterialKey(LimitType, SourceType),
			                       UMaterialInstanceDynamic::Create(BaseCollisionMaterial, GetTransientPackage()));
		}
	}

	FAnimNodeEditMode::EnterMode(InEditorNode, InRuntimeNode);
}

void FKawaiiPhysicsEditMode::ExitMode()
{
	UnbindDelegates();

	GraphNode = nullptr;
	RuntimeNode = nullptr;
	CollisionMaterials.Reset();

	FAnimNodeEditMode::ExitMode();
}

void FKawaiiPhysicsEditMode::AddReferencedObjects(FReferenceCollector& Collector)
{
	FAnimNodeEditMode::AddReferencedObjects(Collector);

	for (TPair<FCollisionMaterialKey, TObjectPtr<UMaterialInstanceDynamic>>& Pair : CollisionMaterials)
	{
		Collector.AddReferencedObject(Pair.Value);
	}
}

void FKawaiiPhysicsEditMode::Render(const FSceneView* View, FViewport* Viewport, FPrimitiveDrawInterface* PDI)
{
	const USkeletalMeshComponent* SkelMeshComp = GetAnimPreviewScene().GetPreviewMeshComponent();

	if (!RuntimeNode || !GraphNode)
	{
		FAnimNodeEditMode::Render(View, Viewport, PDI);
		return;
	}

	if (SkelMeshComp && SkelMeshComp->GetSkeletalMeshAsset() && SkelMeshComp->GetSkeletalMeshAsset()->GetSkeleton() &&
		FAnimWeight::IsRelevant(RuntimeNode->GetAlpha()) && RuntimeNode->IsRecentlyEvaluated())
	{
		UpdateCollisionMaterials();

		RenderModifyBones(PDI);
		RenderLimitAngle(PDI);
		RenderSyncBone(PDI);
		RenderSphericalLimits(PDI);
		RenderCapsuleLimit(PDI);
		RenderTaperedCapsuleLimit(PDI);
		RenderBoxLimit(PDI);
		RenderPlanarLimit(PDI);
		RenderBoneConstraint(PDI);
		RenderExternalForces(PDI);

		PDI->SetHitProxy(nullptr);

		if (IsValidSelectCollision())
		{
			if (const FCollisionLimitBase* Collision = GetSelectCollisionLimitRuntime())
			{
				FTransform BoneTransform = FTransform::Identity;
				if (Collision->DrivingBone.BoneIndex >= 0 && RuntimeNode->ForwardedPose.GetPose().GetNumBones() > 0)
				{
					BoneTransform = RuntimeNode->ForwardedPose.GetComponentSpaceTransform(
						Collision->DrivingBone.GetCompactPoseIndex(
							RuntimeNode->ForwardedPose.GetPose().GetBoneContainer()));
				}

				FVector CollisionLocation = Collision->Location;
				FQuat CollisionRotation = Collision->Rotation;
				if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
				{
					const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
					CollisionLocation = BaseBoneSpace2ComponentSpace.TransformPosition(CollisionLocation);
					CollisionRotation = BaseBoneSpace2ComponentSpace.TransformRotation(CollisionRotation);
				}

				PDI->DrawPoint(BoneTransform.GetLocation(), FLinearColor::White, 10.0f, SDPG_Foreground);
				DrawDashedLine(PDI, CollisionLocation, BoneTransform.GetLocation(),
				               FLinearColor::White, 1, SDPG_Foreground);
				DrawCoordinateSystem(PDI, BoneTransform.GetLocation(), CollisionRotation.Rotator(), 20,
				                     SDPG_World + 1);
			}
		}
	}

	FAnimNodeEditMode::Render(View, Viewport, PDI);
}

void FKawaiiPhysicsEditMode::RenderModifyBones(FPrimitiveDrawInterface* PDI) const
{
	if (GraphNode->bEnableDebugDrawBone)
	{
		for (auto& Bone : RuntimeNode->ModifyBones)
		{
			// 固定サブステップ時も表示がメッシュと揃うよう、シミュレーション状態ではなく出力位置を描く
			FVector BoneLocation = Bone.OutputLocation;
			if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
			{
				const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
				BoneLocation = BaseBoneSpace2ComponentSpace.TransformPosition(BoneLocation);
			}

			PDI->DrawPoint(BoneLocation, FLinearColor::White, 5.0f, SDPG_Foreground);

			if (Bone.PhysicsSettings.Radius > 0)
			{
				auto Color = Bone.bBridgeDummy
					             ? FColor::Green
					             : (Bone.bInterBoneDummy ? FColor::Cyan : (Bone.bDummy ? FColor::Red : FColor::Yellow));
				DrawWireSphere(PDI, BoneLocation, Color, Bone.PhysicsSettings.Radius, 16, SDPG_Foreground);
			}

			for (const int32 ChildIndex : Bone.ChildIndices)
			{
				FVector ChildBoneLocation = RuntimeNode->ModifyBones[ChildIndex].OutputLocation;
				if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
				{
					const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
					ChildBoneLocation = BaseBoneSpace2ComponentSpace.TransformPosition(ChildBoneLocation);
				}

				DrawDashedLine(PDI, BoneLocation, ChildBoneLocation,
				               FLinearColor::White, 1, SDPG_Foreground);
			}
		}
	}
}

void FKawaiiPhysicsEditMode::RenderLimitAngle(FPrimitiveDrawInterface* PDI) const
{
	if (GraphNode->bEnableDebugDrawLimitAngle)
	{
		const FTransform SimToPreview = RuntimeNode->GetBaseBoneSpace2ComponentSpace();

		for (auto& Bone : RuntimeNode->ModifyBones)
		{
			if (!Bone.HasParent() || !RuntimeNode->IsAngleLimitTargetBone(Bone))
			{
				continue;
			}

			const FKawaiiPhysicsModifyBone& ParentBone =
				RuntimeNode->ModifyBones[RuntimeNode->GetAngleLimitParentIndex(Bone)];
			const FVector PoseOffset = Bone.PoseLocation - ParentBone.PoseLocation;
			const FVector PoseDirection = PoseOffset.GetSafeNormal();
			if (PoseDirection.IsNearlyZero())
			{
				continue;
			}

			// 制限はポーズ方向を基準に判定されるので、シミュレーション後の方向ではなくポーズ方向へ描く
			if (Bone.PhysicsSettings.LimitAngleMode == EKawaiiPhysicsLimitAngleMode::PerAxis)
			{
				KawaiiPhysicsEditModePrivate::DrawPerAxisLimitShape(PDI, FTransform(ParentBone.OutputLocation) * SimToPreview, ParentBone.PoseRotation,
				                      PoseDirection, PoseOffset.Size(), Bone.PhysicsSettings.PerAxisLimitAngle,
				                      RuntimeNode->BoneForwardAxis);
			}
			else if (Bone.PhysicsSettings.LimitAngle > 0.0f)
			{
				const FTransform ConeTransform =
					FTransform(PoseDirection.Rotation(), ParentBone.OutputLocation) * SimToPreview;
				const float Angle = FMath::DegreesToRadians(Bone.PhysicsSettings.LimitAngle);
				// Per Axis と同じくボーン長で描き、チェーンの太さに埋もれないようにする
				DrawCone(PDI, FScaleMatrix(PoseOffset.Size()) * ConeTransform.ToMatrixNoScale(),
				         Angle,
				         Angle, 24, true, FLinearColor::White,
				         GEngine->ConstraintLimitMaterialPrismatic->GetRenderProxy(), SDPG_World);
			}
		}
	}
}

void FKawaiiPhysicsEditMode::RenderSyncBone(FPrimitiveDrawInterface* PDI) const
{
	if (!GraphNode->bEnableDebugDrawSyncBone)
	{
		return;
	}

	auto ApplyDirectionFilterAndAlpha = [&](double& Delta, const float& Alpha,
	                                        const ESyncBoneDirection Direction)
	{
		if (Direction != ESyncBoneDirection::None &&
			(Direction == ESyncBoneDirection::Both ||
				(Direction == ESyncBoneDirection::Positive && Delta > 0) ||
				(Direction == ESyncBoneDirection::Negative && Delta < 0)))
		{
			Delta = FMath::Lerp(0.0f, Delta, Alpha);
		}
		else
		{
			Delta = 0.0f;
		}
	};

	auto DrawForceArrow = [&](const FVector& Force, const FVector& Location)
	{
		const FRotator Rotation = FRotationMatrix::MakeFromX(Force.GetSafeNormal()).Rotator();
		const FMatrix TransformMatrix = FRotationMatrix(Rotation) * FTranslationMatrix(Location);
		DrawDirectionalArrow(PDI, TransformMatrix, FLinearColor::Green, Force.Length(), 2.0f, SDPG_Foreground);
	};

	for (auto& SyncBone : RuntimeNode->SyncBones)
	{
		// InitialPoseLocation
		DrawBox(PDI, FTranslationMatrix(SyncBone.InitialPoseLocation), FVector(1.0f),
		        GEngine->ConstraintLimitMaterialY->GetRenderProxy(), SDPG_World);

		// Current SyncBone Location
		DrawBox(PDI, FTranslationMatrix(SyncBone.InitialPoseLocation + SyncBone.DeltaDistance), FVector(1.0f),
		        GEngine->ConstraintLimitMaterialY->GetRenderProxy(), SDPG_World);

		// DeltaMovement
		DrawDashedLine(PDI, SyncBone.InitialPoseLocation,
		               SyncBone.InitialPoseLocation + SyncBone.DeltaDistance,
		               FLinearColor::Green, 0.1f, SDPG_World);

		// Distance attenuation radii
		if (SyncBone.bEnableDistanceAttenuation)
		{
			const FVector Center = SyncBone.InitialPoseLocation + SyncBone.DeltaDistance;
			// current location in component space
			if (SyncBone.AttenuationInnerRadius > 0.0f)
			{
				DrawWireSphere(PDI, Center, FLinearColor(0.0f, 0.8f, 1.0f), SyncBone.AttenuationInnerRadius, 24,
				               SDPG_World);
			}
			if (SyncBone.AttenuationOuterRadius > 0.0f)
			{
				DrawWireSphere(PDI, Center, FLinearColor(0.0f, 0.3f, 0.0f), SyncBone.AttenuationOuterRadius, 24,
				               SDPG_World);
			}
		}

		// Force By SyncForce
		FVector Force = SyncBone.DeltaDistance;
		ApplyDirectionFilterAndAlpha(Force.X, SyncBone.GlobalScale.X, SyncBone.ApplyDirectionX);
		ApplyDirectionFilterAndAlpha(Force.Y, SyncBone.GlobalScale.Y, SyncBone.ApplyDirectionY);
		ApplyDirectionFilterAndAlpha(Force.Z, SyncBone.GlobalScale.Z, SyncBone.ApplyDirectionZ);
		DrawForceArrow(Force, SyncBone.InitialPoseLocation);

		// Target Bone
		for (auto& TargetRoot : SyncBone.TargetRoots)
		{
			TargetRoot.DebugDraw(PDI, RuntimeNode);
			for (auto& ChildTarget : TargetRoot.ChildTargets)
			{
				ChildTarget.DebugDraw(PDI, RuntimeNode);
			}
		}
	}
}

void FKawaiiPhysicsEditMode::UpdateCollisionMaterials()
{
	const UKawaiiPhysicsEditorSettings* Settings = GetDefault<UKawaiiPhysicsEditorSettings>();
	for (const TPair<FCollisionMaterialKey, TObjectPtr<UMaterialInstanceDynamic>>& Pair : CollisionMaterials)
	{
		const FLinearColor& Color = Settings->GetCollisionDrawStyle(Pair.Key.Key).GetColor(Pair.Key.Value);
		Pair.Value->SetVectorParameterValue(KawaiiPhysicsEditModePrivate::CollisionMaterialColorName, Color);
		Pair.Value->SetScalarParameterValue(KawaiiPhysicsEditModePrivate::CollisionMaterialOpacityName, Color.A);
	}
}

const FMaterialRenderProxy* FKawaiiPhysicsEditMode::GetCollisionMaterialProxy(FPrimitiveDrawInterface* PDI,
                                                                              const ECollisionLimitType LimitType,
                                                                              const ECollisionSourceType SourceType) const
{
	// ヒットテストには色も不透明度も関係しない。クリック判定が変わらないよう従来のマテリアルで描く
	// （ConstraintLimitMaterial はカメラ側へ押し出す WPO を持つ）。不透明度 0 でもクリックで選択できる
	if (PDI->IsHitTesting() && SourceType != ECollisionSourceType::PhysicsAsset)
	{
		return GEngine->ConstraintLimitMaterialPrismatic->GetRenderProxy();
	}

	const TObjectPtr<UMaterialInstanceDynamic>* Material =
		CollisionMaterials.Find(FCollisionMaterialKey(LimitType, SourceType));
	return Material ? (*Material)->GetRenderProxy() : nullptr;
}

template <typename TLimit, typename TDrawLimit>
void FKawaiiPhysicsEditMode::RenderLimitsPerSource(FPrimitiveDrawInterface* PDI, const ECollisionLimitType LimitType,
                                                   const TArray<TLimit>& NodeLimits, const TArray<TLimit>& DataLimits,
                                                   const TDrawLimit& DrawLimit) const
{
	for (int32 i = 0; i < NodeLimits.Num(); i++)
	{
		DrawLimit(NodeLimits[i], i, GetCollisionMaterialProxy(PDI, LimitType, ECollisionSourceType::AnimNode), true);
	}

	for (int32 i = 0; i < DataLimits.Num(); i++)
	{
		const ECollisionSourceType SourceType = DataLimits[i].SourceType;
		if (SourceType == ECollisionSourceType::DataAsset || SourceType == ECollisionSourceType::PhysicsAsset ||
			SourceType == ECollisionSourceType::Mirror)
		{
			// 直接編集できる DataAsset 由来だけクリックで選択でき、PhysicsAsset / Mirror 由来は表示のみ
			DrawLimit(DataLimits[i], i, GetCollisionMaterialProxy(PDI, LimitType, SourceType),
			          SourceType == ECollisionSourceType::DataAsset);
		}
	}
}

void FKawaiiPhysicsEditMode::RenderSphericalLimits(FPrimitiveDrawInterface* PDI) const
{
	if (!GraphNode->bEnableDebugDrawSphereLimit)
	{
		return;
	}

	const FKawaiiPhysicsCollisionDrawStyle& Style = GetDefault<UKawaiiPhysicsEditorSettings>()->Sphere;

	auto DrawSphereLimit = [&](const auto& Sphere, int32 Index, const FMaterialRenderProxy* MaterialProxy, bool bUseHit)
	{
		if (Sphere.bEnable && Sphere.Radius > 0)
		{
			FVector Location = Sphere.Location;
			FQuat Rotation = Sphere.Rotation;
			if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
			{
				const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
				Location = BaseBoneSpace2ComponentSpace.TransformPosition(Location);
				Rotation = BaseBoneSpace2ComponentSpace.TransformRotation(Rotation);
			}

			PDI->SetHitProxy(bUseHit
				                 ? new HKawaiiPhysicsHitProxy(ECollisionLimitType::Spherical, Index, Sphere.SourceType)
				                 : nullptr);
			DrawSphere(PDI, Location, FRotator::ZeroRotator, FVector(Sphere.Radius), 24, 6, MaterialProxy,
			           SDPG_World);
			if (Style.bDrawBorder)
			{
				DrawWireSphere(PDI, Location, Style.BorderColor, Sphere.Radius, 24, SDPG_World, Style.BorderThickness);
			}
			DrawCoordinateSystem(PDI, Location, Rotation.Rotator(), Sphere.Radius, SDPG_World + 1);
			PDI->SetHitProxy(nullptr);
		}
	};

	RenderLimitsPerSource(PDI, ECollisionLimitType::Spherical, RuntimeNode->SphericalLimits,
	                      RuntimeNode->SphericalLimitsData, DrawSphereLimit);
}

void FKawaiiPhysicsEditMode::RenderCapsuleLimit(FPrimitiveDrawInterface* PDI) const
{
	if (!GraphNode->bEnableDebugDrawCapsuleLimit)
	{
		return;
	}

	const FKawaiiPhysicsCollisionDrawStyle& Style = GetDefault<UKawaiiPhysicsEditorSettings>()->Capsule;

	auto DrawCapsule = [&](const auto& Capsule, int32 Index, const FMaterialRenderProxy* MaterialProxy,
	                       bool bUseHit)
	{
		if (Capsule.bEnable && Capsule.Radius > 0 && Capsule.Length > 0)
		{
			FVector Location = Capsule.Location;
			FQuat Rotation = Capsule.Rotation;
			if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
			{
				const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
				Location = BaseBoneSpace2ComponentSpace.TransformPosition(Location);
				Rotation = BaseBoneSpace2ComponentSpace.TransformRotation(Rotation);
			}

			FVector XAxis = Rotation.GetAxisX();
			FVector YAxis = Rotation.GetAxisY();
			FVector ZAxis = Rotation.GetAxisZ();

			PDI->SetHitProxy(bUseHit
				                 ? new HKawaiiPhysicsHitProxy(ECollisionLimitType::Capsule, Index, Capsule.SourceType)
				                 : nullptr);

			DrawCylinder(PDI, Location, XAxis, YAxis, ZAxis, Capsule.Radius, 0.5f * Capsule.Length, 25,
			             MaterialProxy, SDPG_World);
			DrawSphere(PDI, Location + ZAxis * Capsule.Length * 0.5f, Rotation.Rotator(),
			           FVector(Capsule.Radius), 24, 6, MaterialProxy, SDPG_World);
			DrawSphere(PDI, Location - ZAxis * Capsule.Length * 0.5f, Rotation.Rotator(),
			           FVector(Capsule.Radius), 24, 6, MaterialProxy, SDPG_World);
			if (Style.bDrawBorder)
			{
				DrawWireCapsule(PDI, Location, XAxis, YAxis, ZAxis, Style.BorderColor, Capsule.Radius,
				                0.5f * Capsule.Length + Capsule.Radius, 25, SDPG_World, Style.BorderThickness);
			}
			DrawCoordinateSystem(PDI, Location, Rotation.Rotator(), Capsule.Radius, SDPG_World + 1);
			PDI->SetHitProxy(nullptr);
		}
	};

	RenderLimitsPerSource(PDI, ECollisionLimitType::Capsule, RuntimeNode->CapsuleLimits,
	                      RuntimeNode->CapsuleLimitsData, DrawCapsule);
}

void FKawaiiPhysicsEditMode::RenderTaperedCapsuleLimit(FPrimitiveDrawInterface* PDI) const
{
	if (!GraphNode->bEnableDebugDrawTaperedCapsuleLimit)
	{
		return;
	}

	const FKawaiiPhysicsCollisionDrawStyle& Style = GetDefault<UKawaiiPhysicsEditorSettings>()->TaperedCapsule;

	auto DrawTaperedCapsule = [&](const auto& TaperedCapsule, int32 Index, const FMaterialRenderProxy* MaterialProxy,
	                              bool bUseHit)
	{
		if (TaperedCapsule.bEnable &&
		    (TaperedCapsule.GetClampedRadius0() > 0 || TaperedCapsule.GetClampedRadius1() > 0))
		{
			FVector Location = TaperedCapsule.Location;
			FQuat Rotation = TaperedCapsule.Rotation;
			if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
			{
				const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
				Location = BaseBoneSpace2ComponentSpace.TransformPosition(Location);
				Rotation = BaseBoneSpace2ComponentSpace.TransformRotation(Rotation);
			}

			// HitProxy は直接編集できる source（ノード直下 / DataAsset）だけに持たせ、PhysicsAsset / Mirror 由来は表示のみ
			HKawaiiPhysicsHitProxy* HitProxy = bUseHit
				                                      ? new HKawaiiPhysicsHitProxy(
					                                      ECollisionLimitType::TaperedCapsule, Index,
					                                      TaperedCapsule.SourceType)
				                                      : nullptr;
			PDI->SetHitProxy(HitProxy);

			KawaiiPhysicsEditModePrivate::DrawTaperedCapsuleSolverShape(PDI, Location, Rotation, TaperedCapsule.GetClampedRadius0(),
			                               TaperedCapsule.GetClampedRadius1(), TaperedCapsule.GetEffectiveLength(), MaterialProxy,
			                               HitProxy ? HitProxy->Id : FHitProxyId(), Style);
			DrawCoordinateSystem(PDI, Location, Rotation.Rotator(),
			                     TaperedCapsule.GetFallbackSphereRadius(), SDPG_World + 1);
			PDI->SetHitProxy(nullptr);
		}
	};

	RenderLimitsPerSource(PDI, ECollisionLimitType::TaperedCapsule, RuntimeNode->TaperedCapsuleLimits,
	                      RuntimeNode->TaperedCapsuleLimitsData, DrawTaperedCapsule);
}

void FKawaiiPhysicsEditMode::RenderBoxLimit(FPrimitiveDrawInterface* PDI) const
{
	if (!GraphNode->bEnableDebugDrawBoxLimit)
	{
		return;
	}

	const FKawaiiPhysicsCollisionDrawStyle& Style = GetDefault<UKawaiiPhysicsEditorSettings>()->Box;

	auto DrawBoxLimit = [&](const auto& Box, int32 Index, const FMaterialRenderProxy* MaterialProxy, bool bUseHit)
	{
		const FVector ClampedExtent = Box.GetClampedExtent();
		if (Box.bEnable && ClampedExtent.SizeSquared() > 0)
		{
			FTransform BoxTransform(Box.Rotation, Box.Location);
			if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
			{
				const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
				BoxTransform = BoxTransform * BaseBoneSpace2ComponentSpace;
			}

			PDI->SetHitProxy(bUseHit
				                 ? new HKawaiiPhysicsHitProxy(ECollisionLimitType::Box, Index, Box.SourceType)
				                 : nullptr);

			DrawBox(PDI, BoxTransform.ToMatrixWithScale(), ClampedExtent, MaterialProxy, SDPG_World);
			if (Style.bDrawBorder)
			{
				DrawWireBox(PDI, BoxTransform.ToMatrixWithScale(), FBox(-ClampedExtent, ClampedExtent), Style.BorderColor,
				            SDPG_World, Style.BorderThickness);
			}
			DrawCoordinateSystem(PDI, BoxTransform.GetLocation(), BoxTransform.Rotator(), ClampedExtent.Size(),
			                     SDPG_World + 1);
			PDI->SetHitProxy(nullptr);
		}
	};

	RenderLimitsPerSource(PDI, ECollisionLimitType::Box, RuntimeNode->BoxLimits, RuntimeNode->BoxLimitsData,
	                      DrawBoxLimit);
}

void FKawaiiPhysicsEditMode::RenderPlanarLimit(FPrimitiveDrawInterface* PDI) const
{
	if (!GraphNode->bEnableDebugDrawPlanarLimit)
	{
		return;
	}

	const FKawaiiPhysicsCollisionDrawStyle& Style = GetDefault<UKawaiiPhysicsEditorSettings>()->Planar;

	auto DrawPlanarLimit = [&](const auto& Plane, int32 Index, const FMaterialRenderProxy* MaterialProxy, bool bUseHit)
	{
		FTransform PlaneTransform(Plane.Rotation, Plane.Location);
		if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
		{
			const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
			PlaneTransform = PlaneTransform * BaseBoneSpace2ComponentSpace;
		}
		PlaneTransform.NormalizeRotation();

		PDI->SetHitProxy(bUseHit
			                 ? new HKawaiiPhysicsHitProxy(ECollisionLimitType::Planar, Index, Plane.SourceType)
			                 : nullptr);

		const FMatrix PlaneToWorld = PlaneTransform.ToMatrixWithScale();
		KawaiiPhysicsEditModePrivate::DrawPlanarLimitShape(PDI, PlaneToWorld, MaterialProxy);
		if (Style.bDrawBorder)
		{
			const FVector HalfSize(KawaiiPhysicsEditModePrivate::PlanarLimitHalfSize,
			                       KawaiiPhysicsEditModePrivate::PlanarLimitHalfSize, 0.0f);
			DrawWireBox(PDI, PlaneToWorld, FBox(-HalfSize, HalfSize), Style.BorderColor, SDPG_World,
			            Style.BorderThickness);
		}
		DrawDirectionalArrow(PDI, FRotationMatrix(FRotator(90.0f, 0.0f, 0.0f)) * PlaneToWorld,
		                     FLinearColor::Blue, 50.0f, 20.0f, SDPG_Foreground, 0.5f);
		PDI->SetHitProxy(nullptr);
	};

	RenderLimitsPerSource(PDI, ECollisionLimitType::Planar, RuntimeNode->PlanarLimits, RuntimeNode->PlanarLimitsData,
	                      DrawPlanarLimit);
}

void FKawaiiPhysicsEditMode::RenderBoneConstraint(FPrimitiveDrawInterface* PDI) const
{
	if (GraphNode->bEnableDebugDrawBoneConstraint)
	{
		for (const FModifyBoneConstraint& BoneConstraint : RuntimeNode->MergedBoneConstraints)
		{
			if (BoneConstraint.IsBoneReferenceValid() && !RuntimeNode->ModifyBones.IsEmpty() &&
				RuntimeNode->ModifyBones.IsValidIndex(BoneConstraint.ModifyBoneIndex1) &&
				RuntimeNode->ModifyBones.IsValidIndex(BoneConstraint.ModifyBoneIndex2))
			{
				FTransform BoneTransform1 = FTransform(
					RuntimeNode->ModifyBones[BoneConstraint.ModifyBoneIndex1].PrevRotation,
					RuntimeNode->ModifyBones[BoneConstraint.ModifyBoneIndex1].OutputLocation);
				FTransform BoneTransform2 = FTransform(
					RuntimeNode->ModifyBones[BoneConstraint.ModifyBoneIndex2].PrevRotation,
					RuntimeNode->ModifyBones[BoneConstraint.ModifyBoneIndex2].OutputLocation);

				if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
				{
					const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
					BoneTransform1 = BoneTransform1 * BaseBoneSpace2ComponentSpace;
					BoneTransform2 = BoneTransform2 * BaseBoneSpace2ComponentSpace;
				}

				// 1 -> 2
				FVector Dir = (BoneTransform2.GetLocation() - BoneTransform1.GetLocation()).GetSafeNormal();
				FRotator LookAt = FRotationMatrix::MakeFromX(Dir).Rotator();
				FTransform DrawArrowTransform = FTransform(LookAt, BoneTransform1.GetLocation(),
				                                           BoneTransform1.GetScale3D());
				const float Distance = (BoneTransform1.GetLocation() - BoneTransform2.GetLocation()).Size();
				DrawDirectionalArrow(PDI, DrawArrowTransform.ToMatrixNoScale(), FLinearColor::Red,
				                     Distance, 1, SDPG_Foreground);
				// 2 -> 1
				LookAt = FRotationMatrix::MakeFromX(-Dir).Rotator();
				DrawArrowTransform = FTransform(LookAt, BoneTransform2.GetLocation(), BoneTransform2.GetScale3D());
				DrawDirectionalArrow(PDI, DrawArrowTransform.ToMatrixNoScale(), FLinearColor::Red,
				                     Distance, 1, SDPG_Foreground);
			}
		}
	}
}

void FKawaiiPhysicsEditMode::RenderExternalForces(FPrimitiveDrawInterface* PDI) const
{
	if (GraphNode->bEnableDebugDrawExternalForce)
	{
		for (auto& Force : RuntimeNode->ExternalForces)
		{
			if (!Force.IsValid())
			{
				continue;
			}
			FKawaiiPhysics_ExternalForce* ForcePtr = Force.GetMutablePtr<FKawaiiPhysics_ExternalForce>();
			if (!ForcePtr)
			{
				continue;
			}
			for (const auto& Bone : RuntimeNode->ModifyBones)
			{
				ForcePtr->AnimDrawDebugForEditMode(Bone, *RuntimeNode, PDI);
			}
		}
	}
}

FVector FKawaiiPhysicsEditMode::GetWidgetLocation(ECollisionLimitType CollisionType, int32 Index) const
{
	if (!IsValidSelectCollision())
	{
		return GetAnimPreviewScene().GetPreviewMeshComponent()->GetComponentLocation();
	}

	if (const FCollisionLimitBase* Collision = GetSelectCollisionLimitRuntime())
	{
		// Location はシミュレーション空間の値なので、描画と同じく Component Space へ戻す（BaseBoneSpace 以外は Identity）
		return RuntimeNode->GetBaseBoneSpace2ComponentSpace().TransformPosition(Collision->Location);
	}

	return GetAnimPreviewScene().GetPreviewMeshComponent()->GetComponentLocation();
}

FVector FKawaiiPhysicsEditMode::GetWidgetLocation() const
{
	return GetWidgetLocation(SelectCollisionType, SelectCollisionIndex);
}

bool FKawaiiPhysicsEditMode::GetCustomDrawingCoordinateSystem(FMatrix& InMatrix, void* InData)
{
	if (!IsValidSelectCollision())
	{
		return false;
	}

	FQuat Rotation = FQuat::Identity;
	if (FCollisionLimitBase* Collision = GetSelectCollisionLimitRuntime())
	{
		Rotation = RuntimeNode->GetBaseBoneSpace2ComponentSpace().TransformRotation(Collision->Rotation);
	}

	InMatrix = FTransform(Rotation).ToMatrixNoScale();
	return true;
}

UE_WIDGET::EWidgetMode FKawaiiPhysicsEditMode::GetWidgetMode() const
{
	if (GetSelectCollisionLimitRuntime())
	{
		CurWidgetMode = FindValidWidgetMode(CurWidgetMode);
		return CurWidgetMode;
	}

	return UE_WIDGET::EWidgetMode::WM_Translate;
}

UE_WIDGET::EWidgetMode FKawaiiPhysicsEditMode::FindValidWidgetMode(UE_WIDGET::EWidgetMode InWidgetMode) const
{
	if (InWidgetMode == UE_WIDGET::EWidgetMode::WM_None)
	{
		return UE_WIDGET::EWidgetMode::WM_Translate;
	}

	switch (InWidgetMode)
	{
	case UE_WIDGET::EWidgetMode::WM_Translate:
		return UE_WIDGET::EWidgetMode::WM_Rotate;
	case UE_WIDGET::EWidgetMode::WM_Rotate:
		return UE_WIDGET::EWidgetMode::WM_Scale;
	case UE_WIDGET::EWidgetMode::WM_Scale:
		return UE_WIDGET::EWidgetMode::WM_Translate;
	default: ;
	}

	return UE_WIDGET::EWidgetMode::WM_None;
}

bool FKawaiiPhysicsEditMode::HandleClick(FEditorViewportClient* InViewportClient, HHitProxy* HitProxy,
                                         const FViewportClick& Click)
{
	bool bResult = FAnimNodeEditMode::HandleClick(InViewportClient, HitProxy, Click);

	if (HitProxy != nullptr && HitProxy->IsA(HKawaiiPhysicsHitProxy::StaticGetType()))
	{
		HKawaiiPhysicsHitProxy* KawaiiPhysicsHitProxy = static_cast<HKawaiiPhysicsHitProxy*>(HitProxy);
		SelectCollisionType = KawaiiPhysicsHitProxy->CollisionType;
		SelectCollisionIndex = KawaiiPhysicsHitProxy->CollisionIndex;
		SelectCollisionSourceType = KawaiiPhysicsHitProxy->SourceType;
		// 選択確定時のGuidを保持する（削除はこのGuidで対象を引き、クリック後に配列が変化しても誤削除しない）
		SelectedCollisionGuid = FGuid();
		if (const FCollisionLimitBase* Selected = GetSelectCollisionLimitRuntime())
		{
			SelectedCollisionGuid = Selected->Guid;
		}
		bResult = true;
	}
	else
	{
		SelectCollisionType = ECollisionLimitType::None;
		SelectCollisionIndex = -1;
		SelectedCollisionGuid = FGuid();
	}

	return bResult;
}

bool FKawaiiPhysicsEditMode::InputKey(FEditorViewportClient* InViewportClient, FViewport* InViewport, FKey InKey,
                                      EInputEvent InEvent)
{
	bool bHandled = false;

	if ((InEvent == IE_Pressed) && !IsManipulatingWidget())
	{
		if (InKey == EKeys::SpaceBar)
		{
			GetModeManager()->SetWidgetMode(GetWidgetMode());
			bHandled = true;
			InViewportClient->Invalidate();
		}
		else if (InKey == EKeys::Q)
		{
			const auto CoordSystem = GetModeManager()->GetCoordSystem();
			GetModeManager()->SetCoordSystem(CoordSystem == COORD_Local ? COORD_World : COORD_Local);
		}
		else if (InKey == EKeys::Delete &&
			(SelectCollisionSourceType == ECollisionSourceType::AnimNode ||
				SelectCollisionSourceType == ECollisionSourceType::DataAsset) && IsValidSelectCollision())
		{
			const bool bFromDataAsset = (SelectCollisionSourceType == ECollisionSourceType::DataAsset);
			UKawaiiPhysicsLimitsDataAsset* LimitsDataAsset = RuntimeNode->LimitsDataAsset;

			// DataAsset由来なのにアセットが無効なら何もしない（null deref回避）
			if (!bFromDataAsset || LimitsDataAsset)
			{
				// Undo可能にするためTransactionで包み、編集対象にModify()を呼ぶ
				const FScopedTransaction Transaction(
					LOCTEXT("DeleteKawaiiCollision", "Delete KawaiiPhysics Collision"));
				if (bFromDataAsset)
				{
					LimitsDataAsset->Modify();
				}
				else
				{
					GraphNode->Modify();
				}

				// 削除対象の解決: PreferredIndex(クリック時index)がまだ選択Guidの行を指せばそれを採用し（重複Guidでも
				// クリック行を正確に特定）、stale化していればGuidで引き直す。INDEX_NONE時はGuid一致のみ。
				auto ResolveIndex = [&](auto& Array, int32 PreferredIndex, const FGuid& Guid) -> int32
				{
					if (Array.IsValidIndex(PreferredIndex) &&
						(!Guid.IsValid() || Array[PreferredIndex].Guid == Guid))
					{
						return PreferredIndex;
					}
					if (Guid.IsValid())
					{
						return Array.IndexOfByPredicate(
							[&Guid](const FCollisionLimitBase& Limit) { return Limit.Guid == Guid; });
					}
					return INDEX_NONE;
				};

				// DataAsset由来: SelectCollisionIndexはマージ済みキャッシュ(PhysicsAsset混在)上の位置。runtime/graphは
				// その位置を起点に、アセット配列はマージindexを流用できないためGuidで対応エントリを引いて各1件削除する。
				auto RemoveDataAssetLimit = [&](auto& RuntimeMerged, auto& AssetArray, auto& GraphMerged)
				{
					const int32 RuntimeIndex = ResolveIndex(RuntimeMerged, SelectCollisionIndex, SelectedCollisionGuid);
					// 対象が見つからない/DataAsset由来でなければ何もしない（source不一致のstale選択を弾く）
					if (RuntimeIndex == INDEX_NONE ||
						RuntimeMerged[RuntimeIndex].SourceType != ECollisionSourceType::DataAsset)
					{
						return;
					}
					const FGuid TargetGuid = RuntimeMerged[RuntimeIndex].Guid;

					const int32 AssetIndex = ResolveIndex(AssetArray, INDEX_NONE, TargetGuid);
					if (AssetIndex != INDEX_NONE)
					{
						AssetArray.RemoveAt(AssetIndex);
						LimitsDataAsset->MarkPackageDirty();
					}
					RuntimeMerged.RemoveAt(RuntimeIndex);
					const int32 GraphIndex = ResolveIndex(GraphMerged, SelectCollisionIndex, TargetGuid);
					if (GraphIndex != INDEX_NONE)
					{
						GraphMerged.RemoveAt(GraphIndex);
					}
				};

				// AnimNode由来: SelectCollisionIndexはそのまま*Limits配列の位置。runtime/graphとも同じ解決で1件削除。
				auto RemoveAnimNodeLimit = [&](auto& RuntimeArray, auto& GraphArray)
				{
					const int32 RuntimeIndex = ResolveIndex(RuntimeArray, SelectCollisionIndex, SelectedCollisionGuid);
					if (RuntimeIndex == INDEX_NONE)
					{
						return;
					}
					const FGuid TargetGuid = RuntimeArray[RuntimeIndex].Guid;
					RuntimeArray.RemoveAt(RuntimeIndex);
					const int32 GraphIndex = ResolveIndex(GraphArray, SelectCollisionIndex, TargetGuid);
					if (GraphIndex != INDEX_NONE)
					{
						GraphArray.RemoveAt(GraphIndex);
					}
				};

				switch (SelectCollisionType)
				{
				case ECollisionLimitType::Spherical:
					if (bFromDataAsset)
					{
						RemoveDataAssetLimit(RuntimeNode->SphericalLimitsData, LimitsDataAsset->SphericalLimits,
						                     GraphNode->Node.SphericalLimitsData);
					}
					else
					{
						RemoveAnimNodeLimit(RuntimeNode->SphericalLimits, GraphNode->Node.SphericalLimits);
					}
					break;
				case ECollisionLimitType::Capsule:
					if (bFromDataAsset)
					{
						RemoveDataAssetLimit(RuntimeNode->CapsuleLimitsData, LimitsDataAsset->CapsuleLimits,
						                     GraphNode->Node.CapsuleLimitsData);
					}
					else
					{
						RemoveAnimNodeLimit(RuntimeNode->CapsuleLimits, GraphNode->Node.CapsuleLimits);
					}
					break;
				case ECollisionLimitType::TaperedCapsule:
					if (bFromDataAsset)
					{
						RemoveDataAssetLimit(RuntimeNode->TaperedCapsuleLimitsData,
						                     LimitsDataAsset->TaperedCapsuleLimits,
						                     GraphNode->Node.TaperedCapsuleLimitsData);
					}
					else
					{
						RemoveAnimNodeLimit(RuntimeNode->TaperedCapsuleLimits,
						                    GraphNode->Node.TaperedCapsuleLimits);
					}
					break;
				case ECollisionLimitType::Box:
					if (bFromDataAsset)
					{
						RemoveDataAssetLimit(RuntimeNode->BoxLimitsData, LimitsDataAsset->BoxLimits,
						                     GraphNode->Node.BoxLimitsData);
					}
					else
					{
						RemoveAnimNodeLimit(RuntimeNode->BoxLimits, GraphNode->Node.BoxLimits);
					}
					break;

				case ECollisionLimitType::Planar:
					if (bFromDataAsset)
					{
						RemoveDataAssetLimit(RuntimeNode->PlanarLimitsData, LimitsDataAsset->PlanarLimits,
						                     GraphNode->Node.PlanarLimitsData);
					}
					else
					{
						RemoveAnimNodeLimit(RuntimeNode->PlanarLimits, GraphNode->Node.PlanarLimits);
					}
					break;
				case ECollisionLimitType::None: break;
				default: ;
				}

				// 削除後は選択indexが縮んだ配列の別要素を指すため無効化する
				SelectCollisionIndex = -1;
				SelectCollisionType = ECollisionLimitType::None;
				SelectCollisionSourceType = ECollisionSourceType::AnimNode;
				SelectedCollisionGuid = FGuid();
			}
		}
	}

	return bHandled;
}

ECoordSystem FKawaiiPhysicsEditMode::GetWidgetCoordinateSystem() const
{
	return COORD_Local;
}

void FKawaiiPhysicsEditMode::OnExternalNodePropertyChange(FPropertyChangedEvent& InPropertyEvent)
{
	if (!IsValidSelectCollision())
	{
		SelectCollisionIndex = -1;
		SelectCollisionType = ECollisionLimitType::None;
		CurWidgetMode = UE_WIDGET::EWidgetMode::WM_None;
	}

	if (InPropertyEvent.Property &&
		InPropertyEvent.Property->GetFName() == GET_MEMBER_NAME_CHECKED(FAnimNode_KawaiiPhysics, LimitsDataAsset))
	{
		// LimitsDataAsset差し替え時は旧アセットのdelegateを外してから新アセットへbindし直す（多重bind/解放後通知を防ぐ）。
		// この通知はグラフノードの PostEditChangeProperty から来て、プレビュー（RuntimeNode）へのコピーはその後なので、
		// 新しいアセットはグラフノード側から取る（RuntimeNode はまだ旧アセットを指している）
		RebindLimitsDataAsset(GraphNode ? GraphNode->Node.LimitsDataAsset.Get() : nullptr);
	}
}

void FKawaiiPhysicsEditMode::RebindLimitsDataAsset(UKawaiiPhysicsLimitsDataAsset* NewAsset)
{
	// bind時のアセット基準で外す（実行中にLimitsDataAssetが差し替わっていても確実にRemoveできる）
	if (UKawaiiPhysicsLimitsDataAsset* OldAsset = BoundLimitsDataAsset.Get())
	{
		OldAsset->OnLimitsChanged.Remove(LimitsDataAssetPropertyDelegateHandle);
	}
	LimitsDataAssetPropertyDelegateHandle.Reset();
	BoundLimitsDataAsset = nullptr;

	if (NewAsset)
	{
		LimitsDataAssetPropertyDelegateHandle = NewAsset->OnLimitsChanged.AddSP(
			this, &FKawaiiPhysicsEditMode::OnLimitDataAssetPropertyChange);
		BoundLimitsDataAsset = NewAsset;
	}
}

void FKawaiiPhysicsEditMode::UnbindDelegates()
{
	if (UAnimGraphNode_KawaiiPhysics* OldGraphNode = BoundGraphNode.Get())
	{
		OldGraphNode->OnNodePropertyChanged().Remove(NodePropertyDelegateHandle);
	}
	NodePropertyDelegateHandle.Reset();
	BoundGraphNode = nullptr;

	RebindLimitsDataAsset(nullptr);
}

void FKawaiiPhysicsEditMode::OnLimitDataAssetPropertyChange(FPropertyChangedEvent& InPropertyEvent)
{
	if (!GraphNode || !RuntimeNode)
	{
		return;
	}

	GraphNode->Node.SphericalLimitsData = RuntimeNode->SphericalLimitsData;
	GraphNode->Node.CapsuleLimitsData = RuntimeNode->CapsuleLimitsData;
	GraphNode->Node.TaperedCapsuleLimitsData = RuntimeNode->TaperedCapsuleLimitsData;
	GraphNode->Node.BoxLimitsData = RuntimeNode->BoxLimitsData;
	GraphNode->Node.PlanarLimitsData = RuntimeNode->PlanarLimitsData;
}

bool FKawaiiPhysicsEditMode::IsSelectAnimNodeCollision() const
{
	return SelectCollisionSourceType == ECollisionSourceType::AnimNode;
}

bool FKawaiiPhysicsEditMode::IsValidSelectCollision() const
{
	if (RuntimeNode == nullptr || GraphNode == nullptr || SelectCollisionIndex < 0 || SelectCollisionType ==
		ECollisionLimitType::None)
	{
		return false;
	}

	switch (SelectCollisionType)
	{
	case ECollisionLimitType::Spherical:
		return !IsSelectAnimNodeCollision()
			       ? RuntimeNode->SphericalLimitsData.IsValidIndex(SelectCollisionIndex)
			       : RuntimeNode->SphericalLimits.IsValidIndex(SelectCollisionIndex);
	case ECollisionLimitType::Capsule:
		return !IsSelectAnimNodeCollision()
			       ? RuntimeNode->CapsuleLimitsData.IsValidIndex(SelectCollisionIndex)
			       : RuntimeNode->CapsuleLimits.IsValidIndex(SelectCollisionIndex);
	case ECollisionLimitType::TaperedCapsule:
		return !IsSelectAnimNodeCollision()
			       ? RuntimeNode->TaperedCapsuleLimitsData.IsValidIndex(SelectCollisionIndex)
			       : RuntimeNode->TaperedCapsuleLimits.IsValidIndex(SelectCollisionIndex);
	case ECollisionLimitType::Box:
		return !IsSelectAnimNodeCollision()
			       ? RuntimeNode->BoxLimitsData.IsValidIndex(SelectCollisionIndex)
			       : RuntimeNode->BoxLimits.IsValidIndex(SelectCollisionIndex);
	case ECollisionLimitType::Planar:
		return !IsSelectAnimNodeCollision()
			       ? RuntimeNode->PlanarLimitsData.IsValidIndex(SelectCollisionIndex)
			       : RuntimeNode->PlanarLimits.IsValidIndex(SelectCollisionIndex);
	case ECollisionLimitType::None: break;
	default: ;
	}
	return false;
}

FCollisionLimitBase* FKawaiiPhysicsEditMode::GetSelectCollisionLimitRuntime() const
{
	if (!IsValidSelectCollision())
	{
		return nullptr;
	}

	switch (SelectCollisionType)
	{
	case ECollisionLimitType::Spherical:
		return !IsSelectAnimNodeCollision()
			       ? &(RuntimeNode->SphericalLimitsData[SelectCollisionIndex])
			       : &(RuntimeNode->SphericalLimits[SelectCollisionIndex]);
	case ECollisionLimitType::Capsule:
		return !IsSelectAnimNodeCollision()
			       ? &(RuntimeNode->CapsuleLimitsData[SelectCollisionIndex])
			       : &(RuntimeNode->CapsuleLimits[SelectCollisionIndex]);
	case ECollisionLimitType::TaperedCapsule:
		return !IsSelectAnimNodeCollision()
			       ? &(RuntimeNode->TaperedCapsuleLimitsData[SelectCollisionIndex])
			       : &(RuntimeNode->TaperedCapsuleLimits[SelectCollisionIndex]);
	case ECollisionLimitType::Box:
		return !IsSelectAnimNodeCollision()
			       ? &(RuntimeNode->BoxLimitsData[SelectCollisionIndex])
			       : &(RuntimeNode->BoxLimits[SelectCollisionIndex]);
	case ECollisionLimitType::Planar:
		return !IsSelectAnimNodeCollision()
			       ? &(RuntimeNode->PlanarLimitsData[SelectCollisionIndex])
			       : &(RuntimeNode->PlanarLimits[SelectCollisionIndex]);
	case ECollisionLimitType::None: break;
	default: ;
	}

	return nullptr;
}

FCollisionLimitBase* FKawaiiPhysicsEditMode::GetSelectCollisionLimitGraph() const
{
	if (!IsValidSelectCollision())
	{
		return nullptr;
	}

	switch (SelectCollisionType)
	{
	case ECollisionLimitType::Spherical:
		{
			auto& CollisionLimits = !IsSelectAnimNodeCollision()
				                        ? GraphNode->Node.SphericalLimitsData
				                        : GraphNode->Node.SphericalLimits;
			return CollisionLimits.IsValidIndex(SelectCollisionIndex)
				       ? &CollisionLimits[SelectCollisionIndex]
				       : nullptr;
		}
	case ECollisionLimitType::Capsule:
		{
			auto& CollisionLimits = !IsSelectAnimNodeCollision()
				                        ? GraphNode->Node.CapsuleLimitsData
				                        : GraphNode->Node.CapsuleLimits;
			return CollisionLimits.IsValidIndex(SelectCollisionIndex)
				       ? &CollisionLimits[SelectCollisionIndex]
				       : nullptr;
		}
	case ECollisionLimitType::TaperedCapsule:
		{
			auto& CollisionLimits = !IsSelectAnimNodeCollision()
				                        ? GraphNode->Node.TaperedCapsuleLimitsData
				                        : GraphNode->Node.TaperedCapsuleLimits;
			return CollisionLimits.IsValidIndex(SelectCollisionIndex)
				       ? &CollisionLimits[SelectCollisionIndex]
				       : nullptr;
		}
	case ECollisionLimitType::Box:
		{
			auto& CollisionLimits = !IsSelectAnimNodeCollision()
				                        ? GraphNode->Node.BoxLimitsData
				                        : GraphNode->Node.BoxLimits;
			return CollisionLimits.IsValidIndex(SelectCollisionIndex)
				       ? &CollisionLimits[SelectCollisionIndex]
				       : nullptr;
		}
	case ECollisionLimitType::Planar:
		{
			auto& CollisionLimits = !IsSelectAnimNodeCollision()
				                        ? GraphNode->Node.PlanarLimitsData
				                        : GraphNode->Node.PlanarLimits;
			return CollisionLimits.IsValidIndex(SelectCollisionIndex)
				       ? &CollisionLimits[SelectCollisionIndex]
				       : nullptr;
		}
	case ECollisionLimitType::None: break;
	default: ;
	}

	return nullptr;
}

void FKawaiiPhysicsEditMode::DoTranslation(FVector& InTranslation)
{
	if (InTranslation.IsNearlyZero())
	{
		return;
	}
	if (SelectCollisionSourceType == ECollisionSourceType::Mirror)
	{
		// Mirror由来は自動生成のため編集しない
		return;
	}

	FCollisionLimitBase* CollisionRuntime = GetSelectCollisionLimitRuntime();
	FCollisionLimitBase* CollisionGraph = GetSelectCollisionLimitGraph();
	if (!CollisionRuntime || !CollisionGraph)
	{
		UE_LOG(LogKawaiiPhysics, Warning, TEXT( "Fail to edit limit." ));
		if (SelectCollisionSourceType == ECollisionSourceType::DataAsset)
		{
			UE_LOG(LogKawaiiPhysics, Warning, TEXT( "Please try saving the DataAsset (%s) and compile this ABP." ),
			       *RuntimeNode->LimitsDataAsset.GetName());
		}
		return;
	}

	FVector Offset;
	if (CollisionRuntime->DrivingBone.BoneIndex >= 0)
	{
		const USkeletalMeshComponent* SkelComp = GetAnimPreviewScene().GetPreviewMeshComponent();
		Offset = ConvertCSVectorToBoneSpace(SkelComp, InTranslation, RuntimeNode->ForwardedPose,
		                                    CollisionRuntime->DrivingBone.BoneName, BCS_BoneSpace);
	}
	else
	{
		Offset = InTranslation;
	}
	CollisionRuntime->OffsetLocation += Offset;
	CollisionGraph->OffsetLocation = CollisionRuntime->OffsetLocation;

	// DataAssetがランタイムでnull化されてもキャッシュ由来の選択は残るため、書き戻し前にnullガード
	if (SelectCollisionSourceType == ECollisionSourceType::DataAsset && RuntimeNode->LimitsDataAsset)
	{
		RuntimeNode->LimitsDataAsset->UpdateLimit(CollisionRuntime);
	}
}

void FKawaiiPhysicsEditMode::DoRotation(FRotator& InRotation)
{
	if (InRotation.IsNearlyZero())
	{
		return;
	}
	if (SelectCollisionSourceType == ECollisionSourceType::Mirror)
	{
		// Mirror由来は自動生成のため編集しない
		return;
	}

	FCollisionLimitBase* CollisionRuntime = GetSelectCollisionLimitRuntime();
	FCollisionLimitBase* CollisionGraph = GetSelectCollisionLimitGraph();
	if (!CollisionRuntime || !CollisionGraph)
	{
		UE_LOG(LogKawaiiPhysics, Warning, TEXT( "Fail to edit limit." ));
		if (SelectCollisionSourceType == ECollisionSourceType::DataAsset)
		{
			UE_LOG(LogKawaiiPhysics, Warning, TEXT( "Please try saving the DataAsset (%s) and compile this ABP." ),
			       *RuntimeNode->LimitsDataAsset.GetName());
		}
		return;
	}

	FQuat DeltaQuat;
	if (CollisionRuntime->DrivingBone.BoneIndex >= 0)
	{
		const USkeletalMeshComponent* SkelComp = GetAnimPreviewScene().GetPreviewMeshComponent();
		DeltaQuat = ConvertCSRotationToBoneSpace(SkelComp, InRotation, RuntimeNode->ForwardedPose,
		                                         CollisionRuntime->DrivingBone.BoneName, BCS_BoneSpace);
	}
	else
	{
		DeltaQuat = InRotation.Quaternion();
	}

	CollisionRuntime->OffsetRotation = FRotator(DeltaQuat * CollisionRuntime->OffsetRotation.Quaternion());
	CollisionGraph->OffsetRotation = CollisionRuntime->OffsetRotation;

	// DataAssetがランタイムでnull化されてもキャッシュ由来の選択は残るため、書き戻し前にnullガード
	if (SelectCollisionSourceType == ECollisionSourceType::DataAsset && RuntimeNode->LimitsDataAsset)
	{
		RuntimeNode->LimitsDataAsset->UpdateLimit(CollisionRuntime);
	}
}

void FKawaiiPhysicsEditMode::DoScale(FVector& InScale)
{
	if (SelectCollisionSourceType == ECollisionSourceType::Mirror)
	{
		// Mirror由来は自動生成のため編集しない
		return;
	}
	if (!IsValidSelectCollision() || InScale.IsNearlyZero() || SelectCollisionType == ECollisionLimitType::Planar)
	{
		return;
	}
	FCollisionLimitBase* CollisionRuntime = GetSelectCollisionLimitRuntime();
	FCollisionLimitBase* CollisionGraph = GetSelectCollisionLimitGraph();
	if (!CollisionRuntime || !CollisionGraph)
	{
		UE_LOG(LogKawaiiPhysics, Warning, TEXT( "Fail to edit limit." ));
		if (SelectCollisionSourceType == ECollisionSourceType::DataAsset)
		{
			UE_LOG(LogKawaiiPhysics, Warning, TEXT( "Please try saving the DataAsset (%s) and compile this ABP." ),
			       *RuntimeNode->LimitsDataAsset.GetName());
		}
		return;
	}

	if (SelectCollisionType == ECollisionLimitType::Spherical)
	{
		FSphericalLimit& SphericalLimitRuntime = *static_cast<FSphericalLimit*>(CollisionRuntime);
		FSphericalLimit& SphericalLimitGraph = *static_cast<FSphericalLimit*>(CollisionGraph);

		SphericalLimitRuntime.Radius += InScale.X;
		SphericalLimitRuntime.Radius += InScale.Y;
		SphericalLimitRuntime.Radius += InScale.Z;
		SphericalLimitRuntime.Radius = FMath::Max(SphericalLimitRuntime.Radius, 0.0f);

		SphericalLimitGraph.Radius = SphericalLimitRuntime.Radius;

		if (SelectCollisionSourceType == ECollisionSourceType::DataAsset && RuntimeNode->LimitsDataAsset)
		{
			RuntimeNode->LimitsDataAsset->UpdateLimit(&SphericalLimitRuntime);
		}
	}
	else if (SelectCollisionType == ECollisionLimitType::Capsule)
	{
		FCapsuleLimit& CapsuleLimitRuntime = *static_cast<FCapsuleLimit*>(CollisionRuntime);
		FCapsuleLimit& CapsuleLimitGraph = *static_cast<FCapsuleLimit*>(CollisionGraph);

		CapsuleLimitRuntime.Radius += InScale.X;
		CapsuleLimitRuntime.Radius += InScale.Y;
		CapsuleLimitRuntime.Radius = FMath::Max(CapsuleLimitRuntime.Radius, 0.0f);

		CapsuleLimitRuntime.Length += InScale.Z;
		CapsuleLimitRuntime.Length = FMath::Max(CapsuleLimitRuntime.Length, 0.0f);

		CapsuleLimitGraph.Radius = CapsuleLimitRuntime.Radius;
		CapsuleLimitGraph.Length = CapsuleLimitRuntime.Length;

		if (SelectCollisionSourceType == ECollisionSourceType::DataAsset && RuntimeNode->LimitsDataAsset)
		{
			RuntimeNode->LimitsDataAsset->UpdateLimit(&CapsuleLimitRuntime);
		}
	}
	else if (SelectCollisionType == ECollisionLimitType::TaperedCapsule)
	{
		FTaperedCapsuleLimit& TaperedCapsuleLimitRuntime = *static_cast<FTaperedCapsuleLimit*>(CollisionRuntime);
		FTaperedCapsuleLimit& TaperedCapsuleLimitGraph = *static_cast<FTaperedCapsuleLimit*>(CollisionGraph);

		TaperedCapsuleLimitRuntime.Radius0 += InScale.X;
		TaperedCapsuleLimitRuntime.Radius0 = FMath::Max(TaperedCapsuleLimitRuntime.Radius0, 0.0f);

		TaperedCapsuleLimitRuntime.Radius1 += InScale.Y;
		TaperedCapsuleLimitRuntime.Radius1 = FMath::Max(TaperedCapsuleLimitRuntime.Radius1, 0.0f);

		TaperedCapsuleLimitRuntime.Length += InScale.Z;
		TaperedCapsuleLimitRuntime.Length = FMath::Max(TaperedCapsuleLimitRuntime.Length, 0.0f);

		TaperedCapsuleLimitGraph.Radius0 = TaperedCapsuleLimitRuntime.Radius0;
		TaperedCapsuleLimitGraph.Radius1 = TaperedCapsuleLimitRuntime.Radius1;
		TaperedCapsuleLimitGraph.Length = TaperedCapsuleLimitRuntime.Length;

		if (SelectCollisionSourceType == ECollisionSourceType::DataAsset && RuntimeNode->LimitsDataAsset)
		{
			RuntimeNode->LimitsDataAsset->UpdateLimit(&TaperedCapsuleLimitRuntime);
		}
	}
	else if (SelectCollisionType == ECollisionLimitType::Box)
	{
		FBoxLimit& BoxLimitRuntime = *static_cast<FBoxLimit*>(CollisionRuntime);
		FBoxLimit& BoxLimitGraph = *static_cast<FBoxLimit*>(CollisionGraph);

		BoxLimitRuntime.Extent += InScale;
		BoxLimitRuntime.Extent.X = FMath::Max(BoxLimitRuntime.Extent.X, 0.0f);
		BoxLimitRuntime.Extent.Y = FMath::Max(BoxLimitRuntime.Extent.Y, 0.0f);
		BoxLimitRuntime.Extent.Z = FMath::Max(BoxLimitRuntime.Extent.Z, 0.0f);

		BoxLimitGraph.Extent = BoxLimitRuntime.Extent;

		if (SelectCollisionSourceType == ECollisionSourceType::DataAsset && RuntimeNode->LimitsDataAsset)
		{
			RuntimeNode->LimitsDataAsset->UpdateLimit(&BoxLimitRuntime);
		}
	}
}


bool FKawaiiPhysicsEditMode::ShouldDrawWidget() const
{
	if (IsValidSelectCollision())
	{
		return true;
	}

	return false;
}

void FKawaiiPhysicsEditMode::DrawHUD(FEditorViewportClient* ViewportClient, FViewport* Viewport, const FSceneView* View,
                                     FCanvas* Canvas)
{
	if (!RuntimeNode || !GraphNode)
	{
		FAnimNodeEditMode::DrawHUD(ViewportClient, Viewport, View, Canvas);
		return;
	}

	float FontWidth, FontHeight;
	GEngine->GetSmallFont()->GetCharSize(TEXT('L'), FontWidth, FontHeight);
	constexpr float XOffset = 5.0f;
	float DrawPositionY = Viewport->GetSizeXY().Y / Canvas->GetDPIScale() - (3 + FontHeight) - 100 / Canvas->
		GetDPIScale();

	if (!FAnimWeight::IsRelevant(RuntimeNode->GetAlpha()) || !RuntimeNode->IsRecentlyEvaluated())
	{
		DrawTextItem(
			LOCTEXT("", "This node does not evaluate recently."), Canvas, XOffset, DrawPositionY,
			FontHeight);
		FAnimNodeEditMode::DrawHUD(ViewportClient, Viewport, View, Canvas);
		return;
	}

	DrawTextItem(LOCTEXT("", "Q : Cycle Transform Coordinate System"), Canvas, XOffset, DrawPositionY, FontHeight);
	DrawTextItem(
		LOCTEXT("", "Space : Cycle Between Translate, Rotate and Scale"), Canvas, XOffset, DrawPositionY, FontHeight);
	DrawTextItem(LOCTEXT("", "R : Scale Mode"), Canvas, XOffset, DrawPositionY, FontHeight);
	DrawTextItem(LOCTEXT("", "E : Rotate Mode"), Canvas, XOffset, DrawPositionY, FontHeight);
	DrawTextItem(LOCTEXT("", "W : Translate Mode"), Canvas, XOffset, DrawPositionY, FontHeight);
	DrawTextItem(LOCTEXT("", "------------------"), Canvas, XOffset, DrawPositionY, FontHeight);


	FString CollisionDebugInfo = FString(TEXT("Select Collision : "));
	switch (SelectCollisionType)
	{
	case ECollisionLimitType::Spherical:
		CollisionDebugInfo.Append(FString(TEXT("Spherical")));
		break;
	case ECollisionLimitType::Capsule:
		CollisionDebugInfo.Append(FString(TEXT("Capsule")));
		break;
	case ECollisionLimitType::TaperedCapsule:
		CollisionDebugInfo.Append(FString(TEXT("TaperedCapsule")));
		break;
	case ECollisionLimitType::Box:
		CollisionDebugInfo.Append(FString(TEXT("Box")));
		break;
	case ECollisionLimitType::Planar:
		CollisionDebugInfo.Append(FString(TEXT("Planar")));
		break;
	default:
		CollisionDebugInfo.Append(FString(TEXT("None")));
		break;
	}
	if (SelectCollisionIndex >= 0)
	{
		CollisionDebugInfo.Append(FString(TEXT("[")));
		CollisionDebugInfo.Append(FString::FromInt(SelectCollisionIndex));
		CollisionDebugInfo.Append(FString(TEXT("]")));
	}
	DrawTextItem(FText::FromString(CollisionDebugInfo), Canvas, XOffset, DrawPositionY, FontHeight);

	if (const int32 ForwardAxisMismatchCount = RuntimeNode->CountAngleLimitForwardAxisMismatches())
	{
		DrawTextItem(
			FText::Format(LOCTEXT("PerAxisLimitForwardAxisMismatch",
			                      "Per Axis Limit: {0} bone(s) are more than 45 degrees off Bone Forward Axis. X/Y/Z may not match the parent bone's local axes"),
			              ForwardAxisMismatchCount),
			Canvas, XOffset, DrawPositionY, FontHeight);
	}

	const UDebugSkelMeshComponent* PreviewMeshComponent = GetAnimPreviewScene().GetPreviewMeshComponent();
	if (GraphNode->bEnableDebugBoneLengthRate)
	{
		if (PreviewMeshComponent != nullptr && PreviewMeshComponent->MeshObject != nullptr)
		{
			for (auto& Bone : RuntimeNode->ModifyBones)
			{
				FVector BoneLocation = Bone.OutputLocation;
				if (RuntimeNode->SimulationSpace == EKawaiiPhysicsSimulationSpace::BaseBoneSpace)
				{
					const FTransform& BaseBoneSpace2ComponentSpace = RuntimeNode->GetBaseBoneSpace2ComponentSpace();
					BoneLocation = BaseBoneSpace2ComponentSpace.TransformPosition(BoneLocation);
				}

				// Refer to FAnimationViewportClient::ShowBoneNames
				const FVector BonePos = PreviewMeshComponent->GetComponentTransform().TransformPosition(BoneLocation);
				Draw3DTextItem(FText::AsNumber(Bone.LengthRateFromRoot), Canvas, View,
				               Viewport, BonePos);
			}
		}
	}

	// SyncBone
	if (GraphNode->bEnableDebugDrawSyncBone)
	{
		for (auto& SyncBone : RuntimeNode->SyncBones)
		{
			FString LenText = FString::Printf(TEXT("%.1f / %.1f"), SyncBone.ScaledDeltaDistance.Length(),
			                                  SyncBone.DeltaDistance.Length());
			Draw3DTextItem(FText::FromString(LenText), Canvas, View,
						   Viewport, PreviewMeshComponent->GetComponentTransform().TransformPosition(SyncBone.InitialPoseLocation));
		}
	}

	FAnimNodeEditMode::DrawHUD(ViewportClient, Viewport, View, Canvas);
}

void FKawaiiPhysicsEditMode::DrawTextItem(const FText& Text, FCanvas* Canvas, float X, float& Y, float FontHeight)
{
	FCanvasTextItem TextItem(FVector2D::ZeroVector, Text, GEngine->GetSmallFont(), FLinearColor::White);
	TextItem.EnableShadow(FLinearColor::Black);
	Canvas->DrawItem(TextItem, X, Y);
	Y -= (3 + FontHeight);
}

void FKawaiiPhysicsEditMode::Draw3DTextItem(const FText& Text, FCanvas* Canvas, const FSceneView* View,
                                            const FViewport* Viewport, FVector Location)
{
	const int32 HalfX = Viewport->GetSizeXY().X / 2 / Canvas->GetDPIScale();
	const int32 HalfY = Viewport->GetSizeXY().Y / 2 / Canvas->GetDPIScale();

	const FPlane proj = View->Project(Location);
	if (proj.W > 0.f)
	{
		const int32 XPos = HalfX + (HalfX * proj.X);
		const int32 YPos = HalfY + (HalfY * (proj.Y * -1));
		FCanvasTextItem TextItem(FVector2D(XPos, YPos), Text, GEngine->GetSmallFont(), FLinearColor::White);
		TextItem.EnableShadow(FLinearColor::Black);
		Canvas->DrawItem(TextItem);
	}
}

#undef LOCTEXT_NAMESPACE
