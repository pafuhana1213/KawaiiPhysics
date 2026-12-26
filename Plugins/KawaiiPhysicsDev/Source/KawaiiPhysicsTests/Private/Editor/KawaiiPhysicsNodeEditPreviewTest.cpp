// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "BlueprintEditor.h"
#include "Editor.h"
#include "GraphEditAction.h"
#include "GraphEditor.h"
#include "KawaiiPhysicsAnimBlueprintFixture.h"
#include "KawaiiPhysicsBoneConstraintsDataAsset.h"
#include "KawaiiPhysicsEdUtils.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Subsystems/AssetEditorSubsystem.h"

// ABP エディタでノードを編集したときの、グラフノードの作り直しとプレビューへの反映を確かめる。
namespace KawaiiPhysicsNodeEditPreviewTestPrivate
{
using namespace KawaiiPhysicsAnimBlueprintFixture;

FOptions MakeOptions()
{
	FOptions Options;
	Options.Bones = KawaiiPhysicsNodeFixture::BuildHair(2, 4);
	Options.ConfigureNode = [](FAnimNode_KawaiiPhysics& Node, int32)
	{
		Node.RootBone.BoneName = TEXT("hair_root");
		Node.DummyBoneLength = 0.0f;
		Node.bAllowWorldCollision = false;
		Node.Gravity = FVector(980.0, 0.0, 0.0);
		// 毎フレームの設定更新に頼らず、編集がボーンごとの設定まで届くことを確かめる
		Node.bUpdatePhysicsSettingsInGame = false;
	};
	return Options;
}

UAnimGraphNode_KawaiiPhysics* FindGraphNode(UAnimBlueprint* AnimBlueprint)
{
	const TArray<FKawaiiPhysicsGraphNodeHandle> Handles =
		UKawaiiPhysicsEditorLibrary::CollectKawaiiPhysicsGraphNodes(AnimBlueprint, FGameplayTagContainer(), false);
	return Handles.IsEmpty() ? nullptr : Handles[0].Node.Get();
}

void CopyToPreview(UAnimGraphNode_KawaiiPhysics* GraphNode, FAnimNode_KawaiiPhysics& Preview)
{
	static_cast<UAnimGraphNode_Base*>(GraphNode)->CopyNodeDataToPreviewNode(&Preview);
}

// Details パネルでの PhysicsSettings.Damping の編集と同じ順で通知する
void EditDamping(UAnimGraphNode_KawaiiPhysics* GraphNode, const float Value, const EPropertyChangeType::Type ChangeType,
                 FNotifyHook* NotifyHook = nullptr)
{
	FProperty* NodeProperty = FindFProperty<FProperty>(GraphNode->GetClass(),
		GET_MEMBER_NAME_CHECKED(UAnimGraphNode_KawaiiPhysics, Node));
	FProperty* SettingsProperty = FindFProperty<FProperty>(FAnimNode_KawaiiPhysics::StaticStruct(),
		GET_MEMBER_NAME_CHECKED(FAnimNode_KawaiiPhysics, PhysicsSettings));
	FProperty* DampingProperty = FindFProperty<FProperty>(FKawaiiPhysicsSettings::StaticStruct(),
		GET_MEMBER_NAME_CHECKED(FKawaiiPhysicsSettings, Damping));
	FEditPropertyChain Chain;
	Chain.AddTail(NodeProperty);
	Chain.AddTail(SettingsProperty);
	Chain.AddTail(DampingProperty);
	Chain.SetActivePropertyNode(DampingProperty);
	Chain.SetActiveMemberPropertyNode(NodeProperty);

	static_cast<UObject*>(GraphNode)->PreEditChange(Chain);
	GraphNode->Node.PhysicsSettings.Damping = Value;
	const UObject* EditedObject = GraphNode;
	FPropertyChangedEvent Event(DampingProperty, ChangeType, MakeArrayView(&EditedObject, 1));
	Event.SetActiveMemberProperty(NodeProperty);
	FPropertyChangedChainEvent ChainEvent(Chain, Event);
	static_cast<UObject*>(GraphNode)->PostEditChangeChainProperty(ChainEvent);
	if (NotifyHook)
	{
		NotifyHook->NotifyPostChange(Event, DampingProperty);
	}
}

double MaxDeviationFromPose(const FAnimNode_KawaiiPhysics& Node)
{
	double Max = 0.0;
	for (const FKawaiiPhysicsModifyBone& Bone : Node.ModifyBones)
	{
		Max = FMath::Max(Max, FVector::Dist(Bone.Location, Bone.PoseLocation));
	}
	return Max;
}

// グラフノードの作り直し（ReconstructNode）の回数を数える
struct FScopedReconstructCounter
{
	UEdGraph* Graph;
	FDelegateHandle Handle;
	int32 Count = 0;

	explicit FScopedReconstructCounter(UEdGraph* InGraph) : Graph(InGraph)
	{
		Handle = Graph->AddOnGraphChangedHandler(FOnGraphChanged::FDelegate::CreateLambda(
			[this](const FEdGraphEditAction& Action)
			{
				Count += (Action.Action & GRAPHACTION_EditNode) != 0 ? 1 : 0;
			}));
	}
	~FScopedReconstructCounter() { Graph->RemoveOnGraphChangedHandler(Handle); }
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNodeEditValueTest, "KawaiiPhysics.Editor.NodeEditPreview.ValueEditKeepsSimulation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEditValueTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(MakeOptions());
	UAnimGraphNode_KawaiiPhysics* GraphNode = FindGraphNode(Fixture.AnimBlueprint.Get());
	const TArray<FKawaiiPhysicsReference> Nodes = Fixture.GetNodes();
	if (!TestTrue(TEXT("Fixture is ready"), Fixture.IsReady() && GraphNode && Nodes.Num() == 1))
	{
		return false;
	}
	FAnimNode_KawaiiPhysics& Preview = Nodes[0].GetAnimNode<FAnimNode_KawaiiPhysics>();
	for (int32 Frame = 0; Frame < 20; ++Frame)
	{
		Fixture.StepFrame();
	}
	const int32 BoneCount = Preview.ModifyBones.Num();
	const double DeviationBefore = MaxDeviationFromPose(Preview);
	bool bOk = TestTrue(TEXT("Bones are moving before the edit"), DeviationBefore > 2.0);

	FScopedReconstructCounter Counter(GraphNode->GetGraph());
	const TArray<UEdGraphPin*> PinsBefore = GraphNode->Pins;
	EditDamping(GraphNode, 0.37f, EPropertyChangeType::Interactive);
	EditDamping(GraphNode, 0.42f, EPropertyChangeType::ValueSet);
	bOk &= TestEqual(TEXT("Value edits do not reconstruct the graph node"), Counter.Count, 0);
	bOk &= TestTrue(TEXT("Pins are not recreated"), GraphNode->Pins == PinsBefore);

	CopyToPreview(GraphNode, Preview);
	bOk &= TestEqual(TEXT("Edited value reaches the preview"), Preview.PhysicsSettings.Damping, 0.42f);
	Fixture.StepFrame();
	bOk &= TestEqual(TEXT("Bone count is unchanged"), Preview.ModifyBones.Num(), BoneCount);
	bOk &= TestTrue(TEXT("Simulation continues after the edit"), MaxDeviationFromPose(Preview) > DeviationBefore * 0.5);
	bOk &= TestTrue(TEXT("Edited value reaches every bone without bUpdatePhysicsSettingsInGame"),
		Preview.ModifyBones.Num() > 0 && !Preview.ModifyBones.ContainsByPredicate([](const FKawaiiPhysicsModifyBone& Bone)
		{
			return !FMath::IsNearlyEqual(Bone.PhysicsSettings.Damping, 0.42f);
		}));
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNodeEditStructuralTest, "KawaiiPhysics.Editor.NodeEditPreview.StructuralEditRebuildsBones",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEditStructuralTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Name;
		TFunction<void(FAnimNode_KawaiiPhysics&)> Setup;
		TFunction<void(FAnimNode_KawaiiPhysics&)> Edit;
		int32 ExpectedBones;
	};
	const auto NoSetup = [](FAnimNode_KawaiiPhysics&) {};
	const FCase Cases[] =
	{
		{TEXT("RootBone"), NoSetup,
			[](FAnimNode_KawaiiPhysics& Node) { Node.RootBone = FBoneReference(TEXT("hair_000_0")); }, 4},
		{TEXT("ExcludeBones"), NoSetup,
			[](FAnimNode_KawaiiPhysics& Node) { Node.ExcludeBones.Add(FBoneReference(TEXT("hair_001_0"))); }, 5},
		{TEXT("DummyBoneLength"), NoSetup,
			[](FAnimNode_KawaiiPhysics& Node) { Node.DummyBoneLength = 3.0f; }, 11},
		{TEXT("SimulationBaseBone in BaseBoneSpace"), [](FAnimNode_KawaiiPhysics& Node)
			{
				Node.SimulationSpace = EKawaiiPhysicsSimulationSpace::BaseBoneSpace;
				Node.SimulationBaseBone = FBoneReference(TEXT("hair_root"));
			},
			[](FAnimNode_KawaiiPhysics& Node) { Node.SimulationBaseBone = FBoneReference(TEXT("hair_000_0")); }, 9},
	};

	bool bOk = true;
	for (const FCase& Case : Cases)
	{
		FOptions Options = MakeOptions();
		Options.ConfigureNode = [Base = Options.ConfigureNode, &Case](FAnimNode_KawaiiPhysics& Node, const int32 Index)
		{
			Base(Node, Index);
			Case.Setup(Node);
		};
		FFixture Fixture(Options);
		UAnimGraphNode_KawaiiPhysics* GraphNode = FindGraphNode(Fixture.AnimBlueprint.Get());
		const TArray<FKawaiiPhysicsReference> Nodes = Fixture.GetNodes();
		if (!TestTrue(TEXT("Fixture is ready"), Fixture.IsReady() && GraphNode && Nodes.Num() == 1))
		{
			return false;
		}
		FAnimNode_KawaiiPhysics& Preview = Nodes[0].GetAnimNode<FAnimNode_KawaiiPhysics>();
		for (int32 Frame = 0; Frame < 20; ++Frame)
		{
			Fixture.StepFrame();
		}
		bOk &= TestTrue(FString::Printf(TEXT("%s: bones are moving before the edit"), Case.Name),
			MaxDeviationFromPose(Preview) > 2.0);

		Case.Edit(GraphNode->Node);
		CopyToPreview(GraphNode, Preview);
		Fixture.StepFrame();
		bOk &= TestEqual(FString::Printf(TEXT("%s: bones follow the new setup"), Case.Name),
			Preview.ModifyBones.Num(), Case.ExpectedBones);
		bOk &= TestTrue(FString::Printf(TEXT("%s: simulation restarts from the pose"), Case.Name),
			MaxDeviationFromPose(Preview) < 1.0);

		// 同じ設定をもう一度写しても作り直さない（写したボーン参照は番号が未解決に戻る）
		for (int32 Frame = 0; Frame < 20; ++Frame)
		{
			Fixture.StepFrame();
		}
		CopyToPreview(GraphNode, Preview);
		Fixture.StepFrame();
		bOk &= TestTrue(FString::Printf(TEXT("%s: copying the same settings keeps the simulation"), Case.Name),
			MaxDeviationFromPose(Preview) > 2.0);
	}
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNodeEditReinitRequestTest, "KawaiiPhysics.Editor.NodeEditPreview.ReinitRequests",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEditReinitRequestTest::RunTest(const FString& Parameters)
{
	UAnimGraphNode_KawaiiPhysics* GraphNode = NewObject<UAnimGraphNode_KawaiiPhysics>();
	FAnimNode_KawaiiPhysics& Node = GraphNode->Node;
	FKawaiiPhysicsTestAccessor Accessor;
	const auto CopyAndCheck = [&](const TCHAR* What, const bool bModifyBones, const bool bSyncBones, const bool bLimits)
	{
		Accessor.ClearPendingReinitForTest();
		CopyToPreview(GraphNode, Accessor.Node);
		bool bResult = TestEqual(FString::Printf(TEXT("%s: bone rebuild"), What), Accessor.IsModifyBonesReinitPending(), bModifyBones);
		bResult &= TestEqual(FString::Printf(TEXT("%s: sync bone rebuild"), What), Accessor.IsSyncBonesReinitPending(), bSyncBones);
		bResult &= TestEqual(FString::Printf(TEXT("%s: limit reapply"), What), Accessor.IsLimitAssetsReapplyPending(), bLimits);
		bResult &= TestTrue(FString::Printf(TEXT("%s: bone references are resolved again"), What), Accessor.IsBoneReferencesReinitPending());
		bResult &= TestTrue(FString::Printf(TEXT("%s: bone settings are refreshed"), What), Accessor.IsPhysicsSettingsRefreshPending());
		return bResult;
	};

	CopyToPreview(GraphNode, Accessor.Node);
	bool bOk = CopyAndCheck(TEXT("No change"), false, false, false);
	Node.PhysicsSettings.Radius = 7.0f;
	bOk &= CopyAndCheck(TEXT("Radius"), false, false, false);
	Node.StiffnessCurveData.GetRichCurve()->AddKey(0.0f, 0.5f);
	bOk &= CopyAndCheck(TEXT("StiffnessCurveData"), false, false, false);
	Node.SimulationBaseBone.BoneName = TEXT("base");
	bOk &= CopyAndCheck(TEXT("SimulationBaseBone in ComponentSpace"), false, false, false);
	Node.SphericalLimits.AddDefaulted();
	bOk &= CopyAndCheck(TEXT("SphericalLimits"), false, false, true);
	// Guid だけの振り直しも写す（ビューポートでの削除は Guid で対応を取る）
	Node.SphericalLimits[0].Guid = FGuid::NewGuid();
	bOk &= CopyAndCheck(TEXT("Limit Guid"), false, false, false);
	bOk &= TestTrue(TEXT("Limit Guid is copied"), Accessor.Node.SphericalLimits[0].Guid == Node.SphericalLimits[0].Guid);

	Node.SyncBones.AddDefaulted_GetRef().TargetRoots.AddDefaulted();
	bOk &= CopyAndCheck(TEXT("SyncBones"), false, true, false);
	Accessor.Node.SyncBones[0].TargetRoots[0].ChildTargets.Add(FKawaiiPhysicsSyncTarget(3));
	Node.Gravity = FVector(1.0, 0.0, 0.0);
	bOk &= CopyAndCheck(TEXT("Gravity"), false, false, false);
	bOk &= TestEqual(TEXT("Unrelated edits keep the sync targets"),
		Accessor.Node.SyncBones[0].TargetRoots[0].ChildTargets.Num(), 1);

	Node.BoneConstraints.AddDefaulted();
	bOk &= CopyAndCheck(TEXT("BoneConstraints"), true, false, false);
	Node.BoneConstraintSubdivisionCount = 2;
	bOk &= CopyAndCheck(TEXT("BoneConstraintSubdivisionCount"), true, false, false);
	Node.PhysicsSettings.Radius = 8.0f;
	bOk &= CopyAndCheck(TEXT("Radius with bridge dummies"), true, false, false);
	bOk &= CopyAndCheck(TEXT("No change after all edits"), false, false, false);
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNodeEditCopiedPropertiesTest, "KawaiiPhysics.Editor.NodeEditPreview.CopiesProperties",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEditCopiedPropertiesTest::RunTest(const FString& Parameters)
{
	UAnimGraphNode_KawaiiPhysics* GraphNode = NewObject<UAnimGraphNode_KawaiiPhysics>();
	FAnimNode_KawaiiPhysics& Node = GraphNode->Node;
	Node.WarmUpFrames = 7;
	Node.bUseWarmUpWhenResetDynamics = false;
	Node.bNeedWarmUp = true;
	Node.TeleportDistanceThreshold = 12.0f;
	Node.TeleportRotationThreshold = 34.0f;
	Node.SkelCompMoveScale = FVector(0.1, 0.2, 0.3);
	Node.bAllowWorldCollision = true;
	Node.bOverrideCollisionParams = true;
	Node.CollisionChannelSettings.SetObjectType(ECC_Vehicle);
	Node.CollisionChannelSettings.SetResponseToChannel(ECC_Pawn, ECR_Ignore);
	Node.bIgnoreSelfComponent = false;
	Node.IgnoreBones.Add(FBoneReference(TEXT("ignored")));
	Node.IgnoreBoneNamePrefix.Add(TEXT("prefix"));
	Node.KawaiiPhysicsTag = FGameplayTag::RequestGameplayTag(TEXT("KawaiiPhysics.Test.PresetSource"));

	FAnimNode_KawaiiPhysics Preview;
	CopyToPreview(GraphNode, Preview);

	bool bOk = TestEqual(TEXT("WarmUpFrames"), Preview.WarmUpFrames, 7);
	bOk &= TestFalse(TEXT("bUseWarmUpWhenResetDynamics"), Preview.bUseWarmUpWhenResetDynamics);
	bOk &= TestTrue(TEXT("bNeedWarmUp"), Preview.bNeedWarmUp);
	bOk &= TestEqual(TEXT("TeleportDistanceThreshold"), Preview.TeleportDistanceThreshold, 12.0f);
	bOk &= TestEqual(TEXT("TeleportRotationThreshold"), Preview.TeleportRotationThreshold, 34.0f);
	bOk &= TestEqual(TEXT("SkelCompMoveScale"), Preview.SkelCompMoveScale, FVector(0.1, 0.2, 0.3));
	bOk &= TestTrue(TEXT("bAllowWorldCollision"), Preview.bAllowWorldCollision);
	bOk &= TestTrue(TEXT("bOverrideCollisionParams"), Preview.bOverrideCollisionParams);
	bOk &= TestEqual(TEXT("CollisionChannelSettings object type"),
		static_cast<int32>(Preview.CollisionChannelSettings.GetObjectType()), static_cast<int32>(ECC_Vehicle));
	bOk &= TestEqual(TEXT("CollisionChannelSettings response"),
		static_cast<int32>(Preview.CollisionChannelSettings.GetResponseToChannel(ECC_Pawn)), static_cast<int32>(ECR_Ignore));
	bOk &= TestFalse(TEXT("bIgnoreSelfComponent"), Preview.bIgnoreSelfComponent);
	bOk &= TestTrue(TEXT("IgnoreBones"), Preview.IgnoreBones == Node.IgnoreBones);
	bOk &= TestTrue(TEXT("IgnoreBoneNamePrefix"), Preview.IgnoreBoneNamePrefix == Node.IgnoreBoneNamePrefix);
	bOk &= TestTrue(TEXT("KawaiiPhysicsTag"), Node.KawaiiPhysicsTag.IsValid() && Preview.KawaiiPhysicsTag == Node.KawaiiPhysicsTag);

	// 実行時に空回しを終えた後は、別の編集で空回しをやり直さない
	Preview.bNeedWarmUp = false;
	Node.WindScale = 2.0f;
	CopyToPreview(GraphNode, Preview);
	bOk &= TestFalse(TEXT("Other edits do not repeat the warm-up"), Preview.bNeedWarmUp);
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNodeEditShownPinTest, "KawaiiPhysics.Editor.NodeEditPreview.KeepsPinValues",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEditShownPinTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(MakeOptions());
	UAnimGraphNode_KawaiiPhysics* GraphNode = FindGraphNode(Fixture.AnimBlueprint.Get());
	if (!TestTrue(TEXT("Fixture is ready"), Fixture.IsReady() && GraphNode))
	{
		return false;
	}
	const FName PinName = GET_MEMBER_NAME_CHECKED(FAnimNode_KawaiiPhysics, DummyBoneLength);
	const int32 PinIndex = GraphNode->ShowPinForProperties.IndexOfByPredicate(
		[PinName](const FOptionalPinFromProperty& Pin) { return Pin.PropertyName == PinName; });
	if (!TestTrue(TEXT("DummyBoneLength can be shown as a pin"), PinIndex != INDEX_NONE))
	{
		return false;
	}
	GraphNode->SetPinVisibility(true, PinIndex);

	// ピンが決めた値（DummyBoneLength）を、グラフノード側の古い値で上書きしない
	FKawaiiPhysicsTestAccessor Accessor;
	CopyToPreview(GraphNode, Accessor.Node);
	Accessor.Node.DummyBoneLength = 5.0f;
	Accessor.ClearPendingReinitForTest();
	GraphNode->Node.WindScale = 2.0f;
	CopyToPreview(GraphNode, Accessor.Node);
	bool bOk = TestEqual(TEXT("Edited value is copied"), Accessor.Node.WindScale, 2.0f);
	bOk &= TestEqual(TEXT("Value from the pin is kept"), Accessor.Node.DummyBoneLength, 5.0f);
	bOk &= TestFalse(TEXT("Bones are not rebuilt"), Accessor.IsModifyBonesReinitPending());
	return bOk;
}

// ノードを編集しなくても、割り当てた拘束アセットの中身の編集がプレビューに届く
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBoneConstraintsAssetEditTest,
	"KawaiiPhysics.Editor.NodeEditPreview.BoneConstraintsAssetContents",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBoneConstraintsAssetEditTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UKawaiiPhysicsBoneConstraintsDataAsset> Asset(NewObject<UKawaiiPhysicsBoneConstraintsDataAsset>());
	const auto AddConstraint = [&Asset](const TCHAR* Bone1, const TCHAR* Bone2)
	{
		FModifyBoneConstraintData& Data = Asset->BoneConstraintsData.AddDefaulted_GetRef();
		Data.BoneReference1 = FBoneReference(Bone1);
		Data.BoneReference2 = FBoneReference(Bone2);
	};
	AddConstraint(TEXT("hair_000_1"), TEXT("hair_001_1"));
	// 存在しないボーンの拘束があっても、毎フレーム作り直さない
	AddConstraint(TEXT("missing"), TEXT("hair_001_1"));

	KawaiiPhysicsNodeFixture::FOptions Options;
	Options.Bones = KawaiiPhysicsNodeFixture::BuildHair(2, 4);
	Options.ConfigureNode = [&Asset](FAnimNode_KawaiiPhysics& Node)
	{
		Node.RootBone.BoneName = TEXT("hair_root");
		Node.Gravity = FVector(980.0, 0.0, 0.0);
		// ノード側の拘束と自動生成の拘束が前後に並ぶ配置にする
		Node.DummyBoneLength = 3.0f;
		Node.bAutoAddChildDummyBoneConstraint = true;
		Node.BoneConstraintSubdivisionCount = 1;
		FModifyBoneConstraint& Constraint = Node.BoneConstraints.AddDefaulted_GetRef();
		Constraint.Bone1 = FBoneReference(TEXT("hair_000_3"));
		Constraint.Bone2 = FBoneReference(TEXT("hair_001_3"));
		Node.BoneConstraintsDataAsset = Asset.Get();
	};
	KawaiiPhysicsNodeFixture::FFixture Fixture(Options);
	TArray<FModifyBoneConstraint>& Merged = Fixture.Node.MergedBoneConstraints;
	const auto CountConstraints = [&Merged](const bool bDummy)
	{
		return Merged.FilterByPredicate([bDummy](const FModifyBoneConstraint& Constraint)
		{
			return Constraint.bIsDummy == bDummy;
		}).Num();
	};
	// Length は構築時にだけ書かれるので、目印を付けて作り直しを検出する
	constexpr float BuildMark = 12345.0f;
	const auto StaysBuilt = [&](const TCHAR* What)
	{
		Merged[2].Length = BuildMark;
		for (int32 Frame = 0; Frame < 60; ++Frame)
		{
			Fixture.EvaluateFrame();
		}
		return TestEqual(FString::Printf(TEXT("%s: an unchanged asset does not rebuild the bones"), What),
			Merged[2].Length, BuildMark);
	};

	Fixture.EvaluateFrame();
	bool bOk = TestTrue(TEXT("Bones are built"), Fixture.Node.ModifyBones.Num() > 0);
	if (!TestEqual(TEXT("Node and asset constraints are merged"), CountConstraints(false), 3))
	{
		return false;
	}
	bOk &= TestTrue(TEXT("Generated constraints follow them"), CountConstraints(true) > 0);
	bOk &= StaysBuilt(TEXT("Initial"));

	const auto EvaluateAfterEdit = [&Fixture]()
	{
		Fixture.EvaluateFrame();
		Fixture.EvaluateFrame();
	};
	AddConstraint(TEXT("hair_000_2"), TEXT("hair_001_2"));
	EvaluateAfterEdit();
	bOk &= TestEqual(TEXT("Added constraint reaches the preview"), CountConstraints(false), 4);
	bOk &= TestEqual(TEXT("Added constraint uses the asset's bone"), Merged[3].Bone1.BoneName, FName(TEXT("hair_000_2")));
	bOk &= StaysBuilt(TEXT("After adding"));

	Asset->BoneConstraintsData[0].bOverrideCompliance = true;
	Asset->BoneConstraintsData[0].ComplianceType = EXPBDComplianceType::Fat;
	EvaluateAfterEdit();
	bOk &= TestTrue(TEXT("Changed compliance reaches the preview"),
		Merged[1].bOverrideCompliance && Merged[1].ComplianceType == EXPBDComplianceType::Fat);
	bOk &= StaysBuilt(TEXT("After changing the compliance"));

	Asset->BoneConstraintsData[2].bExcludeFromSubdivision = true;
	EvaluateAfterEdit();
	bOk &= TestTrue(TEXT("Changed subdivision opt-out reaches the preview"), Merged[3].bExcludeFromSubdivision);

	Asset->BoneConstraintsData[0].BoneReference2.BoneName = TEXT("hair_001_2");
	EvaluateAfterEdit();
	bOk &= TestEqual(TEXT("Changed bone reaches the preview"), Merged[1].Bone2.BoneName, FName(TEXT("hair_001_2")));

	Asset->BoneConstraintsData.Empty();
	EvaluateAfterEdit();
	bOk &= TestEqual(TEXT("Removed constraints leave the preview"), CountConstraints(false), 1);
	return bOk;
}

// 実際の ABP エディタを開き、Details パネルの編集と同じ通知で確かめる
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNodeEditBlueprintEditorTest, "KawaiiPhysics.Editor.NodeEditPreview.BlueprintEditor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEditBlueprintEditorTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: the Animation Blueprint editor needs rendering"));
		return true;
	}
	UAnimBlueprint* Source = LoadObject<UAnimBlueprint>(nullptr,
		TEXT("/Game/KawaiiPhysicsSample/Examples/01_BoneChain/ABP_01_01_RootBone.ABP_01_01_RootBone"));
	if (!TestNotNull(TEXT("Sample Animation Blueprint"), Source))
	{
		return false;
	}
	// サンプルを変更しないよう、複製を編集する
	TStrongObjectPtr<UAnimBlueprint> AnimBlueprint(DuplicateObject<UAnimBlueprint>(Source, GetTransientPackage()));
	FKismetEditorUtilities::CompileBlueprint(AnimBlueprint.Get());
	UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	AssetEditors->OpenEditorForAsset(AnimBlueprint.Get());
	ON_SCOPE_EXIT { AssetEditors->CloseAllEditorsForAsset(AnimBlueprint.Get()); };

	UAnimGraphNode_KawaiiPhysics* GraphNode = FindGraphNode(AnimBlueprint.Get());
	FBlueprintEditor* Editor = static_cast<FBlueprintEditor*>(
		FKismetEditorUtilities::GetIBlueprintEditorForObject(AnimBlueprint.Get(), false).Get());
	if (!TestTrue(TEXT("Editor is open"), Editor && GraphNode))
	{
		return false;
	}
	const TSharedPtr<SGraphEditor> GraphEditor = Editor->OpenGraphAndBringToFront(GraphNode->GetGraph());
	FAnimNode_KawaiiPhysics* Preview = KawaiiPhysicsEdUtils::ResolveLiveKawaiiPhysicsNode(GraphNode);
	if (!TestTrue(TEXT("Preview node is available"), GraphEditor.IsValid() && Preview))
	{
		return false;
	}
	GraphEditor->ClearSelectionSet();
	GraphEditor->SetNodeSelection(GraphNode, true);

	FScopedReconstructCounter Counter(GraphNode->GetGraph());
	EditDamping(GraphNode, 0.37f, EPropertyChangeType::Interactive, Editor);
	bool bOk = TestEqual(TEXT("Slider value reaches the preview"), Preview->PhysicsSettings.Damping, 0.37f);
	AnimBlueprint->Status = BS_UpToDate;
	EditDamping(GraphNode, 0.42f, EPropertyChangeType::ValueSet, Editor);
	bOk &= TestEqual(TEXT("Committed value reaches the preview"), Preview->PhysicsSettings.Damping, 0.42f);
	bOk &= TestEqual(TEXT("Committed edit marks the Blueprint as modified"), AnimBlueprint->Status, BS_Dirty);
	bOk &= TestEqual(TEXT("Edits do not reconstruct the graph node"), Counter.Count, 0);
	return bOk;
}

} // namespace KawaiiPhysicsNodeEditPreviewTestPrivate

#endif
