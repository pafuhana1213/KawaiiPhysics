// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "KawaiiPhysicsSharedCollisionSubsystem.h"
#include "CollisionQueryParams.h"
#include "Components/BoxComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"

namespace KawaiiPhysicsSimpleWorldGroundTraceTestPrivate
{
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsSimpleWorldGroundTraceSkipsSkeletalMeshTest,
		"KawaiiPhysics.SimpleWorld.GroundTraceSkipsSkeletalMesh",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FKawaiiPhysicsSimpleWorldGroundTraceSkipsSkeletalMeshTest::RunTest(const FString& Parameters)
	{
		const UWorld::InitializationValues Values = UWorld::InitializationValues()
			.AllowAudioPlayback(false).CreateNavigation(false).CreateAISystem(false)
			.CreateFXSystem(false);
		UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None, nullptr, false,
			ERHIFeatureLevel::Num, &Values);
		if (!TestNotNull(TEXT("テスト用 World"), World)) return false;

		bool bOk = true;
		USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr,
			TEXT("/Game/KawaiiPhysicsSample/Model/GrayChan/Mesh/GrayChan.GrayChan"));
		bOk &= TestNotNull(TEXT("ブロックする SkeletalMesh アセット"), Mesh);
		AActor* MeshActor = World->SpawnActor<AActor>();
		AActor* FloorActor = World->SpawnActor<AActor>();
		AActor* ReaderActor = World->SpawnActor<AActor>();
		bOk &= TestNotNull(TEXT("SkeletalMesh Actor"), MeshActor);
		bOk &= TestNotNull(TEXT("床 Actor"), FloorActor);
		bOk &= TestNotNull(TEXT("Reader Actor"), ReaderActor);
		if (bOk)
		{
			USkeletalMeshComponent* Obstacle = NewObject<USkeletalMeshComponent>(MeshActor);
			MeshActor->SetRootComponent(Obstacle);
			Obstacle->SetSkeletalMeshAsset(Mesh);
			Obstacle->SetCollisionObjectType(ECC_WorldDynamic);
			Obstacle->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			Obstacle->SetCollisionResponseToAllChannels(ECR_Block);
			Obstacle->RegisterComponent();

			const FBoxSphereBounds MeshBounds = Obstacle->Bounds;
			const float FloorTopZ = MeshBounds.Origin.Z - MeshBounds.BoxExtent.Z - 30.0f;
			UBoxComponent* Floor = NewObject<UBoxComponent>(FloorActor);
			FloorActor->SetRootComponent(Floor);
			Floor->SetBoxExtent(FVector(500.0f, 500.0f, 10.0f));
			Floor->SetWorldLocation(FVector(MeshBounds.Origin.X, MeshBounds.Origin.Y, FloorTopZ - 10.0f));
			Floor->SetCollisionObjectType(ECC_WorldStatic);
			Floor->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			Floor->SetCollisionResponseToAllChannels(ECR_Block);
			Floor->RegisterComponent();

			USkeletalMeshComponent* Reader = NewObject<USkeletalMeshComponent>(ReaderActor);
			ReaderActor->SetRootComponent(Reader);
			Reader->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Reader->RegisterComponent();
			const FVector TraceStart = MeshBounds.Origin + FVector(0.0f, 0.0f, MeshBounds.BoxExtent.Z + 50.0f);
			const float TraceLength = TraceStart.Z - FloorTopZ + 50.0f;
			Reader->Bounds = FBoxSphereBounds(TraceStart, FVector(1.0f), TraceLength);

			FCollisionQueryParams ControlParams(SCENE_QUERY_STAT(KawaiiPhysicsSimpleWorldGroundControl), false);
			ControlParams.AddIgnoredActor(ReaderActor);
			FHitResult ControlHit;
			bOk &= TestTrue(TEXT("対照: 未フィルタの Trace は SkeletalMesh に当たる"),
				World->LineTraceSingleByChannel(ControlHit, TraceStart,
					TraceStart - FVector(0.0f, 0.0f, TraceLength), ECC_Visibility, ControlParams)
				&& ControlHit.GetComponent() == Obstacle);

			if (bOk)
			{
				UKawaiiPhysicsSharedCollisionSubsystem* Subsystem =
					World->GetSubsystem<UKawaiiPhysicsSharedCollisionSubsystem>();
				bOk &= TestNotNull(TEXT("SimpleWorld Subsystem"), Subsystem);
				if (Subsystem)
				{
					const EKawaiiPhysicsSimpleWorldSkeletalMeshCollision Modes[] = {
						EKawaiiPhysicsSimpleWorldSkeletalMeshCollision::None,
						EKawaiiPhysicsSimpleWorldSkeletalMeshCollision::BoundingBox,
						EKawaiiPhysicsSimpleWorldSkeletalMeshCollision::PhysicsAsset };
					for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
					{
						FKawaiiPhysicsSimpleWorldCollisionDesc Desc;
						Desc.GatherIntervalSec = 0.0f;
						Desc.CollisionChannel = ECC_Visibility;
						Desc.GatherRadiusOverride = 100.0f;
						Desc.bGatherRadiusAllOverridden = true;
						Desc.SkeletalMeshCollision = Modes[ModeIndex];
						auto Entry = Subsystem->FindOrCreateSimpleWorldEntry(Reader, 1, Desc);
						if (!TestTrue(TEXT("SimpleWorld Entry"), Entry.IsValid()))
						{
							bOk = false;
							break;
						}
						Subsystem->Tick(1.0f / 60.0f);
						bOk &= TestTrue(FString::Printf(TEXT("Mode %d: 床の地面 Box"), ModeIndex),
							Entry->bHasGroundBox && Entry->GroundComponent.Get() == Floor
							&& FMath::IsNearlyEqual(Entry->GroundBox.Location.Z + Entry->GroundBox.Extent.Z,
								FloorTopZ, 1.0f));
						const bool bGatheredObstacle = Entry->GatheredComponents.ContainsByPredicate(
							[Obstacle](const FKawaiiPhysicsSimpleWorldCollisionEntry::FGatheredComponent& Component)
							{
								return Component.Component.Get() == Obstacle;
							});
						bOk &= TestEqual(FString::Printf(TEXT("Mode %d: SkeletalMesh 収集方針"), ModeIndex),
							bGatheredObstacle, ModeIndex != 0);
					}
				}
			}
		}
		World->DestroyWorld(false);
		return bOk;
	}
} // namespace KawaiiPhysicsSimpleWorldGroundTraceTestPrivate

#endif // WITH_DEV_AUTOMATION_TESTS
