// Copyright 2019-2026 pafuhana1213. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "KawaiiPhysicsSharedCollisionSubsystem.h"
#include "KawaiiPhysicsNodeFixture.h"
#include "KawaiiPhysicsTestHarness.h"
#include "Animation/AnimInstance.h"
#include "Async/Async.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "KawaiiPhysicsTestGameplayTags.h"

namespace KawaiiPhysicsSharedCollisionLifecycleTestPrivate
{
KP_DEFINE_TEST_GAMEPLAY_TAG_STATIC(TAG_KawaiiPhysicsLifecycle, "KawaiiPhysics.Test.Lifecycle");

	FKawaiiPhysicsSharedCollisionData LifecycleSphere(float Radius)
	{
		FKawaiiPhysicsSharedCollisionData Data;
		Data.SphericalLimits.AddDefaulted_GetRef().Radius = Radius;
		return Data;
	}

	struct FSharedCollisionLifecycleWorld
	{
		UWorld* World;
		AActor* Actor;
		UAnimInstance* Anim;
		UKawaiiPhysicsSharedCollisionSubsystem* Subsystem;

		FSharedCollisionLifecycleWorld()
		{
			const UWorld::InitializationValues Values = UWorld::InitializationValues()
				.AllowAudioPlayback(false).CreatePhysicsScene(false).CreateNavigation(false)
				.CreateAISystem(false).ShouldSimulatePhysics(false).CreateFXSystem(false);
			World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None, nullptr, true,
				ERHIFeatureLevel::Num, &Values);
			Actor = World->SpawnActor<AActor>();
			USkeletalMeshComponent* Mesh = NewObject<USkeletalMeshComponent>(Actor);
			Actor->AddInstanceComponent(Mesh);
			Actor->SetRootComponent(Mesh);
			Anim = NewObject<UAnimInstance>(Mesh);
			Subsystem = World->GetSubsystem<UKawaiiPhysicsSharedCollisionSubsystem>();
		}
		~FSharedCollisionLifecycleWorld() { Destroy(); }
		void Destroy()
		{
			if (World)
			{
				World->DestroyWorld(false);
				World = nullptr;
			}
		}

		void Register(FKawaiiPhysicsTestAccessor& Accessor, bool bSource)
		{
			Accessor.Node.bSharedCollisionSource = bSource;
			Accessor.Node.bUseSharedCollision = !bSource;
			Accessor.Node.SharedCollisionGroupTag = TAG_KawaiiPhysicsLifecycle;
			Accessor.Node.PreUpdate(Anim);
			Accessor.UpdateSharedCollisionRegistration();
		}
		void Cleanup()
		{
			IConsoleVariable* Interval = IConsoleManager::Get().FindConsoleVariable(
				TEXT("a.AnimNode.KawaiiPhysics.SharedCollision.CleanupInterval"));
			Subsystem->Tick(FMath::Max(0.0f, Interval->GetFloat()) + 1.0f);
		}
	};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsSharedCollisionLifecycleTest,
	"KawaiiPhysics.SharedCollision.Lifecycle.Reconnect",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsSharedCollisionLifecycleTest::RunTest(const FString& Parameters)
{
	FSharedCollisionLifecycleWorld Fixture;
	FKawaiiPhysicsTestAccessor Source, Target;
	Fixture.Register(Source, true);
	Fixture.Register(Target, false);
	const auto OldEntry = Source.GetSharedCollisionEntry();
	const auto OldSlot = Source.GetSharedCollisionSourceSlot();
	if (!TestTrue(TEXT("Source and target initially connect"), OldEntry.IsValid() && OldSlot.IsValid()
		&& Target.GetSharedCollisionEntry() == OldEntry))
	{
		return false;
	}

	auto Data = LifecycleSphere(10.0f);
	OldSlot->Publish(Data);
	OldSlot->MarkExpired();
	FKawaiiPhysicsSharedCollisionData ReadData;
	OldEntry->ReadMerged(ReadData);
	TestTrue(TEXT("Expired data is ignored before cleanup"), ReadData.IsEmpty());
	Fixture.Cleanup();
	TestTrue(TEXT("Cleanup retires the source slot even with retained node handles"), OldSlot->IsRetired());
	TestTrue(TEXT("Cleanup retires the empty entry even with retained target handles"), OldEntry->IsRetired());
	TestFalse(TEXT("Registry removes retired entry"), Fixture.Subsystem->FindEntry(Fixture.Actor,
		TAG_KawaiiPhysicsLifecycle).IsValid());

	// A target may keep evaluating while every source remains stopped.
	Target.SetSharedCollisionRetryState(25, true);
	Target.UpdateSharedCollisionRegistration();
	TestFalse(TEXT("Target drops the detached entry"), Target.GetSharedCollisionEntry().IsValid());
	TestFalse(TEXT("Target remains uninitialized while source is absent"), Target.IsSharedCollisionInitialized());
	TestEqual(TEXT("Retirement starts the original retry grace period"), Target.GetSharedCollisionRetryCount(), 1);
	TestFalse(TEXT("Retirement resets an earlier warning"), Target.HasSharedCollisionWarning());

	Source.UpdateSharedCollisionRegistration();
	const auto NewEntry = Source.GetSharedCollisionEntry();
	const auto NewSlot = Source.GetSharedCollisionSourceSlot();
	if (!TestTrue(TEXT("Source resumes by registering fresh handles"), NewEntry.IsValid() && NewSlot.IsValid()
		&& NewEntry != OldEntry && NewSlot != OldSlot))
	{
		return false;
	}
	Data = LifecycleSphere(20.0f);
	NewSlot->Publish(Data);
	Target.UpdateSharedCollisionRegistration();
	TestTrue(TEXT("Continuing target reconnects to the regenerated entry"),
		Target.GetSharedCollisionEntry() == NewEntry && Target.IsSharedCollisionInitialized());
	Target.GetSharedCollisionEntry()->ReadMerged(ReadData);
	TestEqual(TEXT("Resumed source reaches the target"), ReadData.SphericalLimits.Num(), 1);
	if (ReadData.SphericalLimits.Num() == 1)
	{
		TestEqual(TEXT("Target receives the current source shape"), ReadData.SphericalLimits[0].Radius, 20.0f);
	}

	// A different live source keeps the entry registered while this source's slot expires.
	const auto LiveSlot = NewEntry->GetOrCreateSlot(1);
	Data = LifecycleSphere(30.0f);
	LiveSlot->Publish(Data);
	NewSlot->MarkExpired();
	Fixture.Cleanup();
	TestFalse(TEXT("A live source keeps its entry registered"), NewEntry->IsRetired());
	TestTrue(TEXT("Only the stopped source slot is retired"), NewSlot->IsRetired());
	Source.UpdateSharedCollisionRegistration();
	TestTrue(TEXT("Source recovers inside the surviving entry"), Source.GetSharedCollisionEntry() == NewEntry
		&& Source.GetSharedCollisionSourceSlot() != NewSlot);
	Target.UpdateSharedCollisionRegistration();
	TestTrue(TEXT("Target retains a live entry"), Target.GetSharedCollisionEntry() == NewEntry);

	const auto ActiveSlot = Source.GetSharedCollisionSourceSlot();
	Fixture.Destroy();
	TestTrue(TEXT("Deinitialize retires every held entry and source slot"), NewEntry->IsRetired()
		&& ActiveSlot->IsRetired() && LiveSlot->IsRetired());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsSharedCollisionRetirementRaceTest,
	"KawaiiPhysics.SharedCollision.Lifecycle.PublishRetirement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsSharedCollisionRetirementRaceTest::RunTest(const FString& Parameters)
{
	FKawaiiPhysicsSharedCollisionSourceSlot Slot;
	auto Data = LifecycleSphere(10.0f);
	Slot.Publish(Data);
	TestEqual(TEXT("Initial publish increments serial"), Slot.GetPublishSerial(), static_cast<uint64>(1));
	Slot.Retire();
	TestTrue(TEXT("Retired slot remains retired"), Slot.IsRetired());
	auto LateData = LifecycleSphere(60.0f);
	const uint64 Serial = Slot.GetPublishSerial();
	Slot.Publish(LateData);
	TestEqual(TEXT("Late publish is rejected"), Slot.GetPublishSerial(), Serial);
	TestEqual(TEXT("Rejected publish leaves caller data intact"), LateData.SphericalLimits.Num(), 1);
	FKawaiiPhysicsSharedCollisionData Out;
	Slot.AppendTo(Out);
	TestTrue(TEXT("Retained retired handles cannot expose obsolete shapes"), Out.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsSharedCollisionRetryThrottleTest,
	"KawaiiPhysics.SharedCollision.Lifecycle.RetryThrottle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsSharedCollisionRetryThrottleTest::RunTest(const FString& Parameters)
{
	FSharedCollisionLifecycleWorld Fixture;
	FKawaiiPhysicsTestAccessor Target, Source;
	Fixture.Register(Target, false);
	TestFalse(TEXT("Target without source stays uninitialized"), Target.IsSharedCollisionInitialized());
	const IConsoleVariable* Throttle = IConsoleManager::Get().FindConsoleVariable(
		TEXT("a.AnimNode.KawaiiPhysics.SharedCollision.InitRetryThrottleInterval"));
	const int32 Interval = FMath::Max(1, Throttle->GetInt());
	Target.SetSharedCollisionRetryState(FMath::Max(0, Interval - 2), true);
	Fixture.Register(Source, true);
	if (Interval > 1)
	{
		Target.UpdateSharedCollisionRegistration();
		TestFalse(TEXT("A warned target retains the configured retry interval"),
			Target.IsSharedCollisionInitialized());
	}
	Target.UpdateSharedCollisionRegistration();
	TestTrue(TEXT("Target reconnects at the throttle boundary when source appears"),
		Target.IsSharedCollisionInitialized() && Target.GetSharedCollisionEntry() == Source.GetSharedCollisionEntry());
	return true;
}

// 共有コリジョンの読み手を実際に評価し、Source の停止と再接続が押し出しへ反映されることを確かめるための構成。
enum class ERetireShape : uint8 { Sphere, Capsule, TaperedCapsule, Box, Planar };

constexpr ERetireShape GRetireShapes[] = {
	ERetireShape::Sphere, ERetireShape::Capsule, ERetireShape::TaperedCapsule, ERetireShape::Box, ERetireShape::Planar};
const TCHAR* const GRetireShapeNames[] = {
	TEXT("Sphere"), TEXT("Capsule"), TEXT("TaperedCapsule"), TEXT("Box"), TEXT("Planar")};

/** 垂直チェーン（x=0）を +X へ押し出す形状。PlaneX は Planar の位置 */
FKawaiiPhysicsSharedCollisionData MakeRetireShape(const ERetireShape Shape, const double PlaneX = 2.0)
{
	const FVector Location(-3.0, 0.0, -20.0);
	FKawaiiPhysicsSharedCollisionData Data;
	switch (Shape)
	{
	case ERetireShape::Sphere:
		{
			FSphericalLimit& Limit = Data.SphericalLimits.AddDefaulted_GetRef();
			Limit.Location = Location;
			Limit.Radius = 8.0f;
			break;
		}
	case ERetireShape::Capsule:
		{
			FCapsuleLimit& Limit = Data.CapsuleLimits.AddDefaulted_GetRef();
			Limit.Location = Location;
			Limit.Radius = 8.0f;
			break;
		}
	case ERetireShape::TaperedCapsule:
		{
			FTaperedCapsuleLimit& Limit = Data.TaperedCapsuleLimits.AddDefaulted_GetRef();
			Limit.Location = Location;
			Limit.Radius0 = 8.0f;
			Limit.Radius1 = 6.0f;
			break;
		}
	case ERetireShape::Box:
		{
			FBoxLimit& Limit = Data.BoxLimits.AddDefaulted_GetRef();
			Limit.Location = Location;
			Limit.Extent = FVector(8.0);
			break;
		}
	case ERetireShape::Planar:
		{
			FPlanarLimit& Limit = Data.PlanarLimits.AddDefaulted_GetRef();
			Limit.Location = FVector(PlaneX, 0.0, 0.0);
			Limit.Rotation = FQuat::FindBetweenNormals(FVector::UpVector, FVector::ForwardVector);
			Limit.Plane = FPlane(Limit.Location, Limit.Rotation.GetUpVector());
#if WITH_EDITORONLY_DATA
			// 同じ Source が publish し直した平面として扱わせる（Guid が違うと前ステップの平面が引き継がれない）
			Limit.Guid = FGuid(0, 0, 0, 373);
#endif
			break;
		}
	}
	return Data;
}

struct FRetireReaderFixture
{
	KawaiiPhysicsNodeFixture::FFixture Reader;
	FKawaiiPhysicsTestAccessor Source;

	static KawaiiPhysicsNodeFixture::FOptions MakeOptions(const EKawaiiPhysicsSimulationSpace Space)
	{
		KawaiiPhysicsNodeFixture::FOptions Options;
		Options.Bones = KawaiiPhysicsNodeFixture::BuildVerticalChain(4);
		Options.SimulationSpace = Space;
		Options.ConfigureNode = [](FAnimNode_KawaiiPhysics& Node)
		{
			Node.RootBone.BoneName = TEXT("root");
			Node.DummyBoneLength = 0.0f;
			Node.WarmUpFrames = 0;
			Node.bAllowWorldCollision = false;
			Node.bUseSimpleWorldCollision = false;
			Node.Gravity = FVector::ZeroVector;
			// 形状が消えたあと少ないフレームでポーズへ戻す
			Node.PhysicsSettings.Stiffness = 0.3f;
			Node.PhysicsSettings.Damping = 0.5f;
			Node.bUseSharedCollision = true;
			Node.SharedCollisionGroupTag = TAG_KawaiiPhysicsLifecycle;
		};
		return Options;
	}

	explicit FRetireReaderFixture(
		const EKawaiiPhysicsSimulationSpace Space = EKawaiiPhysicsSimulationSpace::ComponentSpace)
		: Reader(MakeOptions(Space))
	{
		Source.Node.bSharedCollisionSource = true;
		Source.Node.SharedCollisionGroupTag = TAG_KawaiiPhysicsLifecycle;
		Source.Node.PreUpdate(Reader.Anim);
	}

	void PublishFromSource(FKawaiiPhysicsSharedCollisionData Data)
	{
		Source.UpdateSharedCollisionRegistration();
		if (const auto Slot = Source.GetSharedCollisionSourceSlot())
		{
			Slot->Publish(Data);
		}
	}

	/** Source が止まり、読み手が次に評価される前に掃除が走った状態にする */
	void RetireSource()
	{
		if (const auto Slot = Source.GetSharedCollisionSourceSlot())
		{
			Slot->MarkExpired();
		}
		const IConsoleVariable* Interval = IConsoleManager::Get().FindConsoleVariable(
			TEXT("a.AnimNode.KawaiiPhysics.SharedCollision.CleanupInterval"));
		Reader.World->GetSubsystem<UKawaiiPhysicsSharedCollisionSubsystem>()->Tick(
			FMath::Max(0.0f, Interval->GetFloat()) + 1.0f);
	}

	void Run(const int32 NumFrames)
	{
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			Reader.EvaluateFrame();
		}
	}

	int32 NumSharedShapes() const
	{
		const FAnimNode_KawaiiPhysics& Node = Reader.Node;
		return Node.GetSharedSphericalLimits().Num() + Node.GetSharedCapsuleLimits().Num()
			+ Node.GetSharedTaperedCapsuleLimits().Num() + Node.GetSharedBoxLimits().Num()
			+ Node.GetSharedPlanarLimits().Num();
	}

	double MaxDeviationFromPose() const
	{
		double Max = 0.0;
		for (const FKawaiiPhysicsModifyBone& Bone : Reader.Node.ModifyBones)
		{
			Max = FMath::Max(Max, FVector::Dist(Bone.OutputLocation, Bone.PoseLocation));
		}
		return Max;
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsSharedCollisionRetiredShapesTest,
	"KawaiiPhysics.SharedCollision.Lifecycle.RetiredShapesStopColliding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsSharedCollisionRetiredShapesTest::RunTest(const FString& Parameters)
{
	// 接続失敗の警告（InitRetryThreshold）が出ない範囲で、押し出しと復帰が収束するフレーム数
	constexpr int32 SettleFrames = 45;
	for (int32 ShapeIndex = 0; ShapeIndex < UE_ARRAY_COUNT(GRetireShapes); ++ShapeIndex)
	{
		const ERetireShape Shape = GRetireShapes[ShapeIndex];
		const TCHAR* Name = GRetireShapeNames[ShapeIndex];
		FRetireReaderFixture Fixture;

		Fixture.PublishFromSource(MakeRetireShape(Shape));
		Fixture.Run(SettleFrames);
		TestEqual(FString::Printf(TEXT("%s: reader holds the published shape"), Name), Fixture.NumSharedShapes(), 1);
		const double PushedDeviation = Fixture.MaxDeviationFromPose();
		TestTrue(FString::Printf(TEXT("%s: published shape pushes the chain (%.4f cm)"), Name, PushedDeviation),
			PushedDeviation > 1.0);

		const auto OldEntry = Fixture.Reader.Accessor.GetSharedCollisionEntry();
		Fixture.RetireSource();
		if (!TestTrue(FString::Printf(TEXT("%s: entry is retired while the reader still holds it"), Name),
			OldEntry.IsValid() && OldEntry->IsRetired()))
		{
			return false;
		}
		Fixture.Run(1);
		TestEqual(FString::Printf(TEXT("%s: retired shape is dropped on the next evaluation"), Name),
			Fixture.NumSharedShapes(), 0);
		Fixture.Run(SettleFrames - 1);
		const double RetiredDeviation = Fixture.MaxDeviationFromPose();
		TestTrue(FString::Printf(TEXT("%s: chain returns to the pose after retirement (%.4f cm)"), Name,
			RetiredDeviation), RetiredDeviation < 0.1);

		// 読み手が先に評価され続けたあとで Source が再開した場合も、次の評価から再び当たる
		Fixture.PublishFromSource(MakeRetireShape(Shape));
		Fixture.Run(1);
		TestEqual(FString::Printf(TEXT("%s: reader receives the shape again on reconnect"), Name),
			Fixture.NumSharedShapes(), 1);
		Fixture.Run(SettleFrames - 1);
		const double ReconnectedDeviation = Fixture.MaxDeviationFromPose();
		TestTrue(FString::Printf(TEXT("%s: chain is pushed again after reconnecting (%.4f cm)"), Name,
			ReconnectedDeviation), ReconnectedDeviation > 1.0);
	}
	return true;
}

// 同じ評価の中で再接続できたときは、Entry が破棄されなかった場合とビット一致する（1 フレームの抜けが無い）。
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKawaiiPhysicsSharedCollisionImmediateReconnectTest,
	"KawaiiPhysics.SharedCollision.Lifecycle.ImmediateReconnectHasNoGap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FKawaiiPhysicsSharedCollisionImmediateReconnectTest::RunTest(const FString& Parameters)
{
	auto TestSameBones = [this](const FString& Label, const FRetireReaderFixture& Actual,
		const FRetireReaderFixture& Expected)
	{
		const auto& ActualBones = Actual.Reader.Node.ModifyBones;
		const auto& ExpectedBones = Expected.Reader.Node.ModifyBones;
		if (!TestEqual(Label + TEXT(": bone count"), ActualBones.Num(), ExpectedBones.Num()))
		{
			return;
		}
		for (int32 Index = 0; Index < ActualBones.Num(); ++Index)
		{
			TestTrue(FString::Printf(TEXT("%s: bone %d matches (%s / %s)"), *Label, Index,
				*ActualBones[Index].OutputLocation.ToString(), *ExpectedBones[Index].OutputLocation.ToString()),
				ActualBones[Index].OutputLocation == ExpectedBones[Index].OutputLocation);
		}
	};

	for (int32 ShapeIndex = 0; ShapeIndex < UE_ARRAY_COUNT(GRetireShapes); ++ShapeIndex)
	{
		const ERetireShape Shape = GRetireShapes[ShapeIndex];
		FRetireReaderFixture Reconnected, Continuous;
		for (FRetireReaderFixture* Fixture : {&Reconnected, &Continuous})
		{
			Fixture->PublishFromSource(MakeRetireShape(Shape));
			Fixture->Run(20);
		}
		const auto OldEntry = Reconnected.Reader.Accessor.GetSharedCollisionEntry();
		Reconnected.RetireSource();
		for (FRetireReaderFixture* Fixture : {&Reconnected, &Continuous})
		{
			Fixture->PublishFromSource(MakeRetireShape(Shape));
			Fixture->Run(1);
		}
		TestTrue(TEXT("Reader moved to a new entry"), OldEntry.IsValid() && OldEntry->IsRetired()
			&& Reconnected.Reader.Accessor.GetSharedCollisionEntry() != OldEntry);
		TestSameBones(GRetireShapeNames[ShapeIndex], Reconnected, Continuous);
	}

	// Planar は前ステップの平面で追い越しを判定する。再接続と同じフレームに平面がボーンを飛び越えても押し出す
	{
		FRetireReaderFixture Reconnected(EKawaiiPhysicsSimulationSpace::WorldSpace);
		FRetireReaderFixture Continuous(EKawaiiPhysicsSimulationSpace::WorldSpace);
		for (FRetireReaderFixture* Fixture : {&Reconnected, &Continuous})
		{
			Fixture->PublishFromSource(MakeRetireShape(ERetireShape::Planar, -20.0));
			Fixture->Run(20);
		}
		Reconnected.RetireSource();
		for (FRetireReaderFixture* Fixture : {&Reconnected, &Continuous})
		{
			Fixture->PublishFromSource(MakeRetireShape(ERetireShape::Planar, 20.0));
			Fixture->Run(1);
		}
		const double Deviation = Continuous.MaxDeviationFromPose();
		TestTrue(FString::Printf(TEXT("Control: overtaking plane pushes the chain (%.4f cm)"), Deviation),
			Deviation > 1.0);
		TestSameBones(TEXT("Overtaking plane"), Reconnected, Continuous);
	}
	return true;
}

} // namespace KawaiiPhysicsSharedCollisionLifecycleTestPrivate

#endif
