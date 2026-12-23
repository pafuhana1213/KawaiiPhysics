// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimGraphNode_KawaiiPhysics.h"
#include "AnimGraphNode_KawaiiPhysicsSharedPublisher.h"
#include "AnimNode_KawaiiPhysics.h"
#include "Animation/AnimBlueprint.h"
#include "Animation/AnimBlueprintGeneratedClass.h"
#include "Animation/AnimInstance.h"
#include "EdGraph/EdGraph.h"
#include "IDetailsView.h"
#include "KawaiiPhysicsEditorCategoryNames.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Guid.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "PropertyPath.h"
#include "UObject/FieldIterator.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace KawaiiPhysicsEditorCategoryTestPrivate
{
	void CollectCategoryMetadata(const UStruct* Struct, TSet<FName>& OutCategories)
	{
		const FName CategoryKey(TEXT("Category"));
		for (TFieldIterator<FProperty> PropertyIt(Struct, EFieldIteratorFlags::IncludeSuper); PropertyIt; ++PropertyIt)
		{
			const FProperty* Property = *PropertyIt;
			if (Property && Property->HasMetaData(CategoryKey))
			{
				OutCategories.Add(FName(*Property->GetMetaData(CategoryKey)));
			}
		}
	}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsEditorCategoryConsistencyTest,
                                 "KawaiiPhysics.Editor.CategoryConsistency",
                                 EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsEditorCategoryConsistencyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;

#if WITH_EDITORONLY_DATA
	TSet<FName> ExistingCategories;
	CollectCategoryMetadata(FAnimNode_KawaiiPhysics::StaticStruct(), ExistingCategories);
	CollectCategoryMetadata(UAnimGraphNode_KawaiiPhysics::StaticClass(), ExistingCategories);
	ExistingCategories.Add(KawaiiPhysicsEditorCategoryNames::KawaiiPhysicsTools);
	ExistingCategories.Add(KawaiiPhysicsEditorCategoryNames::DebugVisualization);
	ExistingCategories.Add(KawaiiPhysicsEditorCategoryNames::CategoryFilter);

	bool bOk = true;
	for (const FName& CategoryName : KawaiiPhysicsEditorCategoryNames::GetCategorySortOrderNames())
	{
		bOk &= TestTrue(
			FString::Printf(TEXT("ソート対象カテゴリが実在すること: %s"), *CategoryName.ToString()),
			ExistingCategories.Contains(CategoryName));
	}

	for (const KawaiiPhysicsEditorCategoryNames::FCategoryFilterGroup& FilterGroup :
	     KawaiiPhysicsEditorCategoryNames::GetFilterGroups())
	{
		for (const FName& CategoryName : FilterGroup.CategoryNames)
		{
			bOk &= TestTrue(
				FString::Printf(TEXT("フィルタグループ %s のカテゴリが実在すること: %s"),
				                *FilterGroup.GroupId.ToString(),
				                *CategoryName.ToString()),
				ExistingCategories.Contains(CategoryName));
		}
	}

	return bOk;
#else
	return true;
#endif
}

	// 利用者が Details で選んだカテゴリフィルタは ini に残るので、テスト中だけ「すべて」に戻す
	struct FScopedCategoryFilterReset
	{
		const TCHAR* Section = TEXT("KawaiiPhysicsEd");
		const TCHAR* Key = TEXT("NodeDetailsCategoryFilter");
		FString SavedValue;
		bool bHadValue = false;

		FScopedCategoryFilterReset()
		{
			bHadValue = GConfig->GetString(Section, Key, SavedValue, GEditorPerProjectIni);
			GConfig->RemoveKey(Section, Key, GEditorPerProjectIni);
		}

		~FScopedCategoryFilterReset()
		{
			if (bHadValue)
			{
				GConfig->SetString(Section, Key, *SavedValue, GEditorPerProjectIni);
			}
		}
	};

	UEdGraph* MakeCategoryTestAnimGraph()
	{
		const FString UniqueSuffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Temp/KawaiiPhysicsCategory_%s"), *UniqueSuffix));
		Package->SetFlags(RF_Transient);
		UAnimBlueprint* AnimBlueprint = Cast<UAnimBlueprint>(FKismetEditorUtilities::CreateBlueprint(
			UAnimInstance::StaticClass(), Package,
			FName(*FString::Printf(TEXT("ABP_KawaiiPhysicsCategory_%s"), *UniqueSuffix)),
			BPTYPE_Normal, UAnimBlueprint::StaticClass(), UAnimBlueprintGeneratedClass::StaticClass()));
		if (!AnimBlueprint)
		{
			return nullptr;
		}

		TArray<UEdGraph*> Graphs;
		AnimBlueprint->GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			if (Graph && Graph->GetName().Contains(TEXT("AnimGraph")))
			{
				return Graph;
			}
		}
		return nullptr;
	}

	template <typename GraphNodeType>
	bool TestCategoriesAreDisplayed(FAutomationTestBase& Test, UEdGraph& Graph, const TArray<FName>& CategoryNames)
	{
		FGraphNodeCreator<GraphNodeType> NodeCreator(Graph);
		GraphNodeType* GraphNode = NodeCreator.CreateNode(false);
		NodeCreator.Finalize();

		FPropertyEditorModule& PropertyEditorModule =
			FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
		const TSharedRef<IDetailsView> DetailsView = PropertyEditorModule.CreateDetailView(FDetailsViewArgs());
		DetailsView->SetObject(GraphNode, true);

		TSet<const FProperty*> DisplayedProperties;
		for (const FPropertyPath& Path : DetailsView->GetPropertiesInOrderDisplayed())
		{
			for (int32 Index = 0; Index < Path.GetNumProperties(); ++Index)
			{
				DisplayedProperties.Add(Path.GetPropertyInfo(Index).Property.Get());
			}
		}

		TSet<FName> NodeCategories;
		TSet<FName> DisplayedCategories;
		for (TFieldIterator<FProperty> PropertyIt(decltype(GraphNode->Node)::StaticStruct()); PropertyIt; ++PropertyIt)
		{
			if (PropertyIt->HasAnyPropertyFlags(CPF_Edit))
			{
				const FName Category(*PropertyIt->GetMetaData(TEXT("Category")));
				NodeCategories.Add(Category);
				if (DisplayedProperties.Contains(*PropertyIt))
				{
					DisplayedCategories.Add(Category);
				}
			}
		}

		bool bOk = true;
		for (const FName& Category : CategoryNames)
		{
			// Kawaii Physics Tools など、ノードのプロパティを持たないカテゴリは対象外
			if (!NodeCategories.Contains(Category))
			{
				continue;
			}
			bOk &= Test.TestTrue(
				FString::Printf(TEXT("Details にカテゴリのプロパティが表示されること: %s"), *Category.ToString()),
				DisplayedCategories.Contains(Category));
			// 5.9 未満では '|' でも表示されるため、名前でも検査する
			bOk &= Test.TestFalse(
				FString::Printf(TEXT("ノードのカテゴリ名に '|' を使わないこと: %s"), *Category.ToString()),
				Category.ToString().Contains(TEXT("|")));
		}
		return bOk;
	}

// UE 5.9 は EditCategory() された '|' 入りカテゴリをサブカテゴリへ移すが、構造体メンバーでは描画されない (#379)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsEditorCategoryDisplayedInDetailsTest,
                                 "KawaiiPhysics.Editor.CategoryDisplayedInDetails",
                                 EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsEditorCategoryDisplayedInDetailsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;

	// AnimGraph ノード共通の Details カスタマイズは Persona が登録する
	FModuleManager::Get().LoadModuleChecked(TEXT("Persona"));
	const FScopedCategoryFilterReset FilterReset;

	UEdGraph* AnimGraph = MakeCategoryTestAnimGraph();
	if (!TestNotNull(TEXT("AnimGraph is found"), AnimGraph))
	{
		return false;
	}

	bool bOk = TestCategoriesAreDisplayed<UAnimGraphNode_KawaiiPhysics>(
		*this, *AnimGraph, KawaiiPhysicsEditorCategoryNames::GetCategorySortOrderNames());
	bOk &= TestCategoriesAreDisplayed<UAnimGraphNode_KawaiiPhysicsSharedPublisher>(
		*this, *AnimGraph, KawaiiPhysicsEditorCategoryNames::GetSharedPublisherCategorySortOrderNames());
	return bOk;
}

} // namespace KawaiiPhysicsEditorCategoryTestPrivate

#endif
