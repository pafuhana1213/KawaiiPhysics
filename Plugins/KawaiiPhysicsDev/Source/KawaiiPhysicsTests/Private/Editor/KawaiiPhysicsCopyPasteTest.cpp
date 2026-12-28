// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "KawaiiPhysicsAnimBlueprintFixture.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphUtilities.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsCopyPasteTest, "KawaiiPhysics.Editor.CopyPaste",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsCopyPasteTest::RunTest(const FString& Parameters)
{
	KawaiiPhysicsAnimBlueprintFixture::FOptions Options;
	Options.Bones = KawaiiPhysicsNodeFixture::BuildHair(2, 3);
	Options.NodeCount = 2;
	Options.ConfigureNode = [](FAnimNode_KawaiiPhysics& Node, int32 Index)
	{
		Node.RootBone.BoneName = KawaiiPhysicsNodeFixture::GetHairBoneName(Index, 0);
	};
	KawaiiPhysicsAnimBlueprintFixture::FFixture Fixture(Options);
	if (!TestTrue(TEXT("AnimBlueprint initializes"), Fixture.IsReady()))
	{
		return false;
	}

	const auto Handles = UKawaiiPhysicsEditorLibrary::CollectKawaiiPhysicsGraphNodes(
		Fixture.AnimBlueprint.Get(), FGameplayTagContainer());
	if (!TestEqual(TEXT("Two source nodes"), Handles.Num(), 2))
	{
		return false;
	}
	UAnimGraphNode_KawaiiPhysics* First = Handles[0].Node.Get();
	UAnimGraphNode_KawaiiPhysics* Second = Handles[1].Node.Get();
	const auto IsConnected = [](const UEdGraphNode* From, const UEdGraphNode* To)
	{
		const UEdGraphPin* Output = From->FindPin(TEXT("Pose"), EGPD_Output);
		const UEdGraphPin* Input = To->FindPin(TEXT("ComponentPose"), EGPD_Input);
		return Output && Input && Output->LinkedTo.Num() == 1 && Output->LinkedTo[0] == Input &&
			Input->LinkedTo.Num() == 1 && Input->LinkedTo[0] == Output;
	};
	if (!IsConnected(First, Second))
	{
		Swap(First, Second);
	}
	if (!TestTrue(TEXT("Source pose link is reciprocal"), IsConnected(First, Second)))
	{
		return false;
	}

	// Import the upstream node first so its output references a pin that has not been imported yet.
	First->PrepareForCopying();
	Second->PrepareForCopying();
	FString Text;
	FEdGraphUtilities::ExportNodesToText({First, Second}, Text);
	TSet<UEdGraphNode*> Pasted;
	FEdGraphUtilities::ImportNodesFromText(First->GetGraph(), Text, Pasted);
	TestTrue(TEXT("Original pose link survives paste"), IsConnected(First, Second));
	if (!TestEqual(TEXT("Both nodes pasted"), Pasted.Num(), 2))
	{
		return false;
	}
	TMap<FName, UEdGraphNode*> Copies;
	for (UEdGraphNode* Node : Pasted)
	{
		if (const auto* Copy = Cast<UAnimGraphNode_KawaiiPhysics>(Node))
		{
			Copies.Add(Copy->Node.RootBone.BoneName, Node);
		}
	}
	const UEdGraphNode* FirstCopy = Copies.FindRef(First->Node.RootBone.BoneName);
	const UEdGraphNode* SecondCopy = Copies.FindRef(Second->Node.RootBone.BoneName);
	return TestTrue(TEXT("Pasted nodes retain their root bones and reciprocal pose link"),
		FirstCopy && SecondCopy && IsConnected(FirstCopy, SecondCopy));
}

#endif
