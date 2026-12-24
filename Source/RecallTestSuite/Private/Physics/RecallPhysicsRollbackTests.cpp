// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Physics/Common/JPRPhysicsCommonShapeTypes.h"
#include "RecallTestPhysicsSimulation.h"

#include <Jolt/Physics/StateRecorderImpl.h>

namespace RecallTestSuite::PhysicsRollback
{
	using namespace RecallTestPhysics;

	/** Deterministic grid layout so bodies start apart from each other, above the floor. */
	FVector3f GridPosition(const int32 Index)
	{
		return FVector3f((Index % 25) * 1.5f, 2.f + (Index / 625) * 1.5f, ((Index / 25) % 25) * 1.5f);
	}

	FString Join(const TArray<FString>& Lines, const int32 Max = 5)
	{
		FString Result;
		for (int32 Index = 0; Index < Lines.Num() && Index < Max; ++Index)
		{
			Result += (Index > 0 ? TEXT("; ") : TEXT("")) + Lines[Index];
		}
		if (Lines.Num() > Max)
		{
			Result += FString::Printf(TEXT("; (+%d more)"), Lines.Num() - Max);
		}
		return Result;
	}

	struct FSavedFrame
	{
		int32 Tick = -1;
		FRecallPhysicsSnapshot Snapshot;
		TArray<float> State;
	};
}

// -------------------------------------------------------------------------------------------------------------
// Regression for the root cause of the rollback assert: FJPRPhysicsBody::CreateAndSetBody used to record a BodyID even when Jolt
// refused to create the body (BodyID index >= MaxBodies, or the slot is already taken). Releasing such a body later
// is what trips BodyManager::RemoveBodyInternal during a rollback.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsBodyCreationFailureTest, "Recall.Physics.Rollback.BodyCreationFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsBodyCreationFailureTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestPhysics;

	// Both refusals below are provoked on purpose and logged as errors by FJPRPhysicsBody::CreateAndSetBody.
	AddExpectedError(TEXT("Jolt refused to create a body"), EAutomationExpectedErrorFlags::Contains, 2);

	constexpr JPH::uint MaxBodies = 64;
	FRecallTestPhysicsWorld World(MaxBodies);

	// A body whose ID index is beyond MaxBodies: Jolt cannot create it.
	{
		FRecallTestPhysicsBody Body;
		const bool bCreated = Body.CreateSphere(World, /*BodyID*/ MaxBodies + 10, JPH::RVec3(0, 5, 0));
		TestFalse(TEXT("Jolt refuses a BodyID beyond MaxBodies"), bCreated);
		TestTrue(TEXT("A body Jolt refused to create must not claim a BodyID (it would be released later with an ID Jolt never allocated)"),
			Body.GetBodyID() == JPH::BodyID::cInvalidBodyID || World.HasBody(Body.GetBodyID()));
	}

	// A body whose ID is already used by a live body: Jolt cannot create it either.
	{
		FRecallTestPhysicsBody First;
		TestTrue(TEXT("First body with ID 5 is created"), First.CreateSphere(World, 5, JPH::RVec3(0, 5, 0)));

		FRecallTestPhysicsBody Second;
		const bool bCreated = Second.CreateSphere(World, 5, JPH::RVec3(2, 5, 0));
		TestFalse(TEXT("Jolt refuses a BodyID that is already taken"), bCreated);
		TestTrue(TEXT("A refused duplicate must not claim the BodyID of the live body (releasing it would destroy the live body)"),
			Second.GetBodyID() == JPH::BodyID::cInvalidBodyID);
	}

	return true;
}

// -------------------------------------------------------------------------------------------------------------
// Basic save / restore behaviours of the tracker.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackRoundTripTest, "Recall.Physics.Rollback.RoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	for (int32 Index = 0; Index < 50; ++Index)
	{
		Sim.SpawnBody(GridPosition(Index));
	}
	for (int32 Tick = 0; Tick < 10; ++Tick)
	{
		Sim.Step();
	}

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();

	for (int32 Tick = 0; Tick < 30; ++Tick)
	{
		Sim.Step();
	}
	TestTrue(TEXT("Simulation moved on after the save"), Sim.CaptureState() != SavedState);

	Sim.Restore(Snapshot);

	TestTrue(TEXT("State is identical after restore"), Sim.CaptureState() == SavedState);
	TestEqual(TEXT("Bookkeeping is consistent after restore"), Join(Sim.Validate()), FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackSpawnAfterSaveTest, "Recall.Physics.Rollback.SpawnAfterSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackSpawnAfterSaveTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Sim.SpawnBody(GridPosition(Index));
	}
	Sim.Step();

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();
	const uint32 SavedSerial = Sim.Tracker.GetSerialNumberGenerator();

	for (int32 Index = 20; Index < 30; ++Index)
	{
		Sim.SpawnBody(GridPosition(Index));
	}
	Sim.Step();

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Bodies spawned after the save are released"), Sim.Tracker.GetBodyRefMap().Num(), 20);
	TestEqual(TEXT("Serial number generator is rolled back"), Sim.Tracker.GetSerialNumberGenerator(), SavedSerial);
	TestTrue(TEXT("State is identical after restore"), Sim.CaptureState() == SavedState);
	TestEqual(TEXT("Bookkeeping is consistent after restore"), Join(Sim.Validate()), FString());

	// Re-spawning reuses the rolled back serial numbers, exactly like a replayed simulation does.
	const FRecallPhysicsBodyHandle Respawned = Sim.SpawnBody(GridPosition(20));
	TestEqual(TEXT("Next serial after restore"), Respawned.SerialNumber, SavedSerial + 1);
	TestEqual(TEXT("Bookkeeping is consistent after respawn"), Join(Sim.Validate()), FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackDespawnAfterSaveTest, "Recall.Physics.Rollback.DespawnAfterSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackDespawnAfterSaveTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Sim.SpawnBody(GridPosition(Index));
	}
	for (int32 Tick = 0; Tick < 5; ++Tick)
	{
		Sim.Step();
	}

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();
	const TArray<FRecallPhysicsBodyHandle> SavedHandles = Sim.GetSortedHandles();

	for (int32 Index = 0; Index < 20; Index += 2)
	{
		Sim.ReleaseBody(SavedHandles[Index]);
	}
	Sim.Step();
	TestEqual(TEXT("Half of the bodies are gone"), Sim.Tracker.GetBodyRefMap().Num(), 10);

	Sim.Restore(Snapshot);

	TestTrue(TEXT("Same handles after restore"), Sim.GetSortedHandles() == SavedHandles);
	TestTrue(TEXT("State is identical after restore"), Sim.CaptureState() == SavedState);
	TestEqual(TEXT("Bookkeeping is consistent after restore"), Join(Sim.Validate()), FString());
	return true;
}

// -------------------------------------------------------------------------------------------------------------
// Soak: thousands of bodies, simulated and saved every tick with spawn/despawn churn, regularly rolled back a few
// frames. Handle serial numbers (== Jolt BodyIDs) used to only grow, which exhausted the BodyID space of the Jolt
// world. They now wrap (FRecallPhysicsBodyTracker::AllocateHandle). MaxBodies is deliberately small so the wrap
// happens many times within the test.
// -------------------------------------------------------------------------------------------------------------

namespace RecallTestSuite::PhysicsRollback
{
	struct FChurnParams
	{
		JPH::uint MaxBodies = 8192;
		int32 InitialBodies = 1500;
		int32 ChurnPerTick = 20;
		int32 RingSize = 32;			// Mirrors RECALL_ROLLBACK_FRAME_BUFFER.
		int32 RollbackInterval = 53;
		int32 MaxRollbackFrames = 8;	// Mirrors RollbackFrameCount.
		int32 TargetTick = 600;
	};

	/**
	 * Entities keep despawning and spawning, every tick is saved in a ring and the simulation is regularly rolled back.
	 * Stops at the first body Jolt refuses and checks state and bookkeeping after every rollback.
	 */
	bool RunChurnSoak(FAutomationTestBase& Test, const FChurnParams& Params)
	{
		FRecallTestPhysicsSimulation Sim(Params.MaxBodies);
		for (int32 Index = 0; Index < Params.InitialBodies; ++Index)
		{
			Sim.SpawnBody(GridPosition(Index));
		}

		TArray<FSavedFrame> Ring;
		Ring.SetNum(Params.RingSize);

		auto SaveFrame = [&](const int32 Tick)
		{
			FSavedFrame& Frame = Ring[Tick % Params.RingSize];
			Frame.Tick = Tick;
			Frame.Snapshot = Sim.Save();
			Frame.State = Sim.CaptureState();
		};
		SaveFrame(0);

		int32 Tick = 0;
		int32 NextRollbackTick = Params.RollbackInterval;
		int32 NumRollbacks = 0;
		int32 NumSpawned = Params.InitialBodies;

		while (Tick < Params.TargetTick)
		{
			++Tick;

			// Scripted churn, a pure function of the tick so a replay does the same thing.
			FRandomStream Stream(Tick);
			TArray<FRecallPhysicsBodyHandle> Live = Sim.GetSortedHandles();
			for (int32 Index = 0; Index < Params.ChurnPerTick && !Live.IsEmpty(); ++Index)
			{
				const int32 Victim = Stream.RandRange(0, Live.Num() - 1);
				Sim.ReleaseBody(Live[Victim]);
				Live.RemoveAtSwap(Victim);
			}
			for (int32 Index = 0; Index < Params.ChurnPerTick; ++Index)
			{
				Sim.SpawnBody(FVector3f(Stream.FRandRange(0.f, 37.f), Stream.FRandRange(2.f, 25.f), Stream.FRandRange(0.f, 37.f)));
				++NumSpawned;
			}

			if (Sim.NumFailedSpawns > 0)
			{
				Test.AddError(FString::Printf(
					TEXT("Jolt refused to create body with serial %u (MaxBodies=%u) at tick %d after %d rollbacks, %d live bodies, %d bodies spawned so far."),
					Sim.FirstFailedSerial, Params.MaxBodies, Tick, NumRollbacks, Sim.Tracker.GetBodyRefMap().Num(), NumSpawned));
				return false;
			}

			Sim.Step();
			SaveFrame(Tick);

			if (Tick == NextRollbackTick)
			{
				NextRollbackTick += Params.RollbackInterval;

				const int32 Back = 1 + (Tick / Params.RollbackInterval) % Params.MaxRollbackFrames;
				const int32 RestoreTick = Tick - Back;
				const FSavedFrame& Frame = Ring[RestoreTick % Params.RingSize];
				if (!Test.TestEqual(TEXT("Ring frame holds the requested tick"), Frame.Tick, RestoreTick))
				{
					return false;
				}

				Sim.Restore(Frame.Snapshot);
				++NumRollbacks;
				Tick = RestoreTick;

				if (!Test.TestTrue(*FString::Printf(TEXT("State identical after rolling back to tick %d"), RestoreTick), Sim.CaptureState() == Frame.State))
				{
					return false;
				}

				const TArray<FString> Errors = Sim.Validate();
				if (!Test.TestTrue(*FString::Printf(TEXT("Bookkeeping consistent after rolling back to tick %d: %s"), RestoreTick, *Join(Errors)), Errors.IsEmpty()))
				{
					return false;
				}
			}
		}

		Test.AddInfo(FString::Printf(TEXT("Churn finished: %d ticks, %d rollbacks, %d live bodies, %d spawned in total, MaxBodies %u, last serial %u"),
			Params.TargetTick, NumRollbacks, Sim.Tracker.GetBodyRefMap().Num(), NumSpawned, Params.MaxBodies, Sim.Tracker.GetSerialNumberGenerator()));
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackSoakTest, "Recall.Physics.Rollback.Soak",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackSoakTest::RunTest(const FString& Parameters)
{
	return RecallTestSuite::PhysicsRollback::RunChurnSoak(*this, RecallTestSuite::PhysicsRollback::FChurnParams{});
}

// -------------------------------------------------------------------------------------------------------------
// Game-like scale: ~10k bodies alive (60% of the BodyID space) with a high spawn/despawn rate. The total number of
// bodies ever created is several times MaxBodies, so serials have to wrap while most of the space is occupied.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackScaleTest, "Recall.Physics.Rollback.Scale",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackScaleTest::RunTest(const FString& Parameters)
{
	RecallTestSuite::PhysicsRollback::FChurnParams Params;
	Params.MaxBodies = 16384;
	Params.InitialBodies = 10000;
	Params.ChurnPerTick = 150;
	Params.RollbackInterval = 37;
	Params.TargetTick = 400;
	return RecallTestSuite::PhysicsRollback::RunChurnSoak(*this, Params);
}

// -------------------------------------------------------------------------------------------------------------
// The state is written without JPH::StateRecorderImpl, it has to stay the same bytes.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackStateBytesTest, "Recall.Physics.Rollback.StateBytes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackStateBytesTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	for (int32 Index = 0; Index < 100; ++Index)
	{
		Sim.SpawnBody(GridPosition(Index));
	}
	for (int32 Tick = 0; Tick < 60; ++Tick)
	{
		Sim.Step();
	}

	JPH::StateRecorderImpl Expected;
	Sim.World.PhysicsSystem->SaveState(Expected);
	for (int32 Index = 0; Index < 100; ++Index)
	{
		Expected.Write(uint32(0)); // An enabled body has no state of its own
	}
	const std::string ExpectedData = Expected.GetData();

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	TestEqual(TEXT("Size of the state"), Snapshot.Data.Num(), static_cast<int32>(ExpectedData.size()));
	TestTrue(TEXT("Same bytes as Jolt's recorder"), Snapshot.Data.Num() == static_cast<int32>(ExpectedData.size())
		&& FMemory::Memcmp(Snapshot.Data.GetData(), ExpectedData.data(), ExpectedData.size()) == 0);
	return true;
}

// -------------------------------------------------------------------------------------------------------------
// The handle was given to a body with another shape after the save: the saved body has to be created again.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackShapeChangedTest, "Recall.Physics.Rollback.ShapeChangedAfterSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackShapeChangedTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const FInstancedStruct Capsule = FInstancedStruct::Make<FJPRPhysicsCapsuleShape>();
	const FRecallPhysicsBodyHandle Kept = Sim.SpawnBody(GridPosition(0), Capsule);
	const FRecallPhysicsBodyHandle Changed = Sim.SpawnBody(GridPosition(1), Capsule);
	Sim.Step();
	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();
	const TSharedPtr<FJPRPhysicsBody> KeptBody = Sim.Tracker.FindBodyRef(Kept)->Body;

	Sim.ReleaseBody(Changed);
	Sim.Tracker.CreateBody(Sim, FMassEntityHandle(), FInstancedStruct::Make<FJPRPhysicsMeshShape>(), FJPRPhysicsBodyParameters(), true, Changed);
	const TSharedPtr<FJPRPhysicsBody> OtherBody = Sim.Tracker.FindBodyRef(Changed)->Body;

	Sim.Restore(Snapshot);
	const FRecallPhysicsBodyRef* ChangedRef = Sim.Tracker.FindBodyRef(Changed);
	TestTrue(TEXT("The unchanged body is kept"), Sim.Tracker.FindBodyRef(Kept)->Body == KeptBody);
	TestTrue(TEXT("The changed body is created again"), ChangedRef->Body != OtherBody);
	TestTrue(TEXT("With its saved shape"), ChangedRef->Shape.GetScriptStruct() == FJPRPhysicsCapsuleShape::StaticStruct());
	TestTrue(TEXT("State is identical after restore"), Sim.CaptureState() == SavedState);
	TestEqual(TEXT("Bookkeeping is consistent after restore"), Join(Sim.Validate()), FString());
	return true;
}

// -------------------------------------------------------------------------------------------------------------
// Performance: the loop to iterate on the save/restore cost.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsRollbackPerformanceTest, "Recall.Physics.Rollback.Performance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsRollbackPerformanceTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	constexpr int32 BodyCount = 10000;
	constexpr int32 ChurnCount = 100;
	constexpr int32 Iterations = 30;
	constexpr double MaxMilliseconds = 1000.0; // Loose bound: only catches a pathological regression

	FRecallTestPhysicsSimulation Sim;
	const FInstancedStruct Shape = FInstancedStruct::Make<FJPRPhysicsCapsuleShape>();
	for (int32 Index = 0; Index < BodyCount; ++Index)
	{
		Sim.SpawnBody(GridPosition(Index), Shape);
	}
	Sim.Step();

	FRecallPhysicsSnapshot Snapshot;
	TArray<double> SaveTimes, RestoreTimes, ChurnRestoreTimes;
	for (int32 Iteration = 0; Iteration < Iterations; ++Iteration)
	{
		const double SaveStart = FPlatformTime::Seconds();
		Sim.Tracker.Save(Sim, Snapshot);
		SaveTimes.Add(FPlatformTime::Seconds() - SaveStart);
		const TArray<float> SavedState = Sim.CaptureState();

		Sim.Step();
		const double RestoreStart = FPlatformTime::Seconds();
		Sim.Restore(Snapshot);
		RestoreTimes.Add(FPlatformTime::Seconds() - RestoreStart);
		TestTrue(TEXT("State is identical after restore"), Sim.CaptureState() == SavedState);

		// A rollback after a few frames of gameplay: bodies destroyed and created
		const TArray<FRecallPhysicsBodyHandle> Handles = Sim.GetSortedHandles();
		for (int32 Index = 0; Index < ChurnCount; ++Index)
		{
			Sim.ReleaseBody(Handles[(Index * 97) % Handles.Num()]);
			Sim.SpawnBody(GridPosition(BodyCount + Index), Shape);
		}
		const double ChurnStart = FPlatformTime::Seconds();
		Sim.Restore(Snapshot);
		ChurnRestoreTimes.Add(FPlatformTime::Seconds() - ChurnStart);
		TestTrue(TEXT("State is identical after restore with churn"), Sim.CaptureState() == SavedState);
	}

	// The median is not affected by the other programs that are running
	auto GetMedianMs = [](TArray<double>& Times)
	{
		Times.Sort();
		return Times[Times.Num() / 2] * 1000.0;
	};
	const double SaveMs = GetMedianMs(SaveTimes);
	const double RestoreMs = GetMedianMs(RestoreTimes);
	const double ChurnRestoreMs = GetMedianMs(ChurnRestoreTimes);
	AddInfo(FString::Printf(TEXT("%d bodies, median: Save %.3f ms, Restore %.3f ms, Restore (%d destroyed/created) %.3f ms"),
		BodyCount, SaveMs, RestoreMs, ChurnCount, ChurnRestoreMs));

	TestTrue(TEXT("Save time"), SaveMs < MaxMilliseconds);
	TestTrue(TEXT("Restore time"), RestoreMs < MaxMilliseconds);
	TestTrue(TEXT("Churn restore time"), ChurnRestoreMs < MaxMilliseconds);
	return Sim.NumFailedSpawns == 0;
}

// -------------------------------------------------------------------------------------------------------------
// Constraints. Jolt keeps its own constraint objects, they have to follow the tracker's references on every
// release and restore, otherwise they outlive their bodies or survive a rollback that should have removed them.
// -------------------------------------------------------------------------------------------------------------

namespace RecallTestSuite::PhysicsRollback
{
	/** Spawns a few bodies and steps once so the saved state is not the initial one. */
	TArray<FRecallPhysicsBodyHandle> SpawnConstraintBodies(FRecallTestPhysicsSimulation& Sim, const int32 Count = 4)
	{
		TArray<FRecallPhysicsBodyHandle> Handles;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Handles.Add(Sim.SpawnBody(GridPosition(Index)));
		}
		Sim.Step();
		return Handles;
	}

	bool CheckConsistent(FAutomationTestBase& Test, const FRecallTestPhysicsSimulation& Sim, const TCHAR* When)
	{
		const TArray<FString> Errors = Sim.Validate();
		return Test.TestTrue(*FString::Printf(TEXT("Bookkeeping consistent %s: %s"), When, *Join(Errors)), Errors.IsEmpty());
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsConstraintStaleOnRestoreTest, "Recall.Physics.Rollback.Constraints.StaleOnRestore",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsConstraintStaleOnRestoreTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnConstraintBodies(Sim);

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();

	// A constraint created after the save must be gone after the rollback, in Jolt too.
	TestTrue(TEXT("Constraint created"), Sim.AddConstraint(Handles[0], Handles[1]));
	Sim.Step();
	TestEqual(TEXT("Jolt has the new constraint"), static_cast<int32>(Sim.World.GetNumConstraints()), 1);

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Tracker has no constraint after restore"), Sim.Tracker.GetConstrainRefs().Num(), 0);
	TestEqual(TEXT("Jolt has no constraint after restore"), static_cast<int32>(Sim.World.GetNumConstraints()), 0);
	CheckConsistent(*this, Sim, TEXT("after restoring over a stale constraint"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsConstraintRecreatedOnRestoreTest, "Recall.Physics.Rollback.Constraints.RecreatedOnRestore",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsConstraintRecreatedOnRestoreTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnConstraintBodies(Sim);

	TestTrue(TEXT("Constraint created"), Sim.AddConstraint(Handles[0], Handles[1]));
	Sim.Step();
	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();

	// The constraint is removed after the save, the rollback must bring it back.
	Sim.RemoveAllConstraints(Handles[0], Handles[1]);
	Sim.Step();
	TestEqual(TEXT("Jolt has no constraint before restore"), static_cast<int32>(Sim.World.GetNumConstraints()), 0);

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Tracker has the constraint after restore"), Sim.Tracker.GetConstrainRefs().Num(), 1);
	TestEqual(TEXT("Jolt has the constraint after restore"), static_cast<int32>(Sim.World.GetNumConstraints()), 1);
	TestTrue(TEXT("State identical after restore"), Sim.CaptureState() == SavedState);
	CheckConsistent(*this, Sim, TEXT("after recreating a constraint"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsConstraintReleaseBodyTest, "Recall.Physics.Rollback.Constraints.ReleaseBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsConstraintReleaseBodyTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnConstraintBodies(Sim);

	TestTrue(TEXT("Constraint created"), Sim.AddConstraint(Handles[0], Handles[1]));

	// Releasing a constrained body must take its constraint with it, Jolt keeps raw pointers to constrained bodies.
	Sim.ReleaseBody(Handles[0]);

	TestEqual(TEXT("Tracker dropped the constraint"), Sim.Tracker.GetConstrainRefs().Num(), 0);
	TestEqual(TEXT("Jolt dropped the constraint"), static_cast<int32>(Sim.World.GetNumConstraints()), 0);
	for (int32 Step = 0; Step < 10; ++Step)
	{
		Sim.Step();
	}
	CheckConsistent(*this, Sim, TEXT("after releasing a constrained body"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsConstraintReleasedBodyRestoredTest, "Recall.Physics.Rollback.Constraints.ReleasedBodyRestored",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsConstraintReleasedBodyRestoredTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnConstraintBodies(Sim);

	TestTrue(TEXT("Constraint created"), Sim.AddConstraint(Handles[0], Handles[1]));
	Sim.Step();
	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();

	// One side of the constraint is despawned after the save. The rollback recreates the body and the constraint.
	Sim.ReleaseBody(Handles[0]);
	Sim.Step();

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Tracker has the constraint after restore"), Sim.Tracker.GetConstrainRefs().Num(), 1);
	TestEqual(TEXT("Jolt has exactly one constraint after restore"), static_cast<int32>(Sim.World.GetNumConstraints()), 1);
	TestTrue(TEXT("State identical after restore"), Sim.CaptureState() == SavedState);
	CheckConsistent(*this, Sim, TEXT("after restoring a released constrained body"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsConstraintSpawnedAfterSaveTest, "Recall.Physics.Rollback.Constraints.SpawnedAfterSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsConstraintSpawnedAfterSaveTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	SpawnConstraintBodies(Sim);
	const FRecallPhysicsSnapshot Snapshot = Sim.Save();

	// Both bodies and their constraint appear after the save: the rollback releases the bodies and must drop the constraint first.
	const FRecallPhysicsBodyHandle Extra1 = Sim.SpawnBody(GridPosition(10));
	const FRecallPhysicsBodyHandle Extra2 = Sim.SpawnBody(GridPosition(11));
	TestTrue(TEXT("Constraint created"), Sim.AddConstraint(Extra1, Extra2));
	Sim.Step();

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Tracker has no constraint after restore"), Sim.Tracker.GetConstrainRefs().Num(), 0);
	TestEqual(TEXT("Jolt has no constraint after restore"), static_cast<int32>(Sim.World.GetNumConstraints()), 0);
	for (int32 Step = 0; Step < 10; ++Step)
	{
		Sim.Step();
	}
	CheckConsistent(*this, Sim, TEXT("after restoring over bodies spawned with a constraint"));
	return true;
}

// -------------------------------------------------------------------------------------------------------------
// Teardown: URecallPhysicsSubsystem::ReleasePhysicsObjects releases every body while iterating BodyRefMap and passes
// It.Key() straight to ReleaseBody. The key lives inside the map element that ReleaseBody removes, so ReleaseBody must
// not read its handle parameter after the removal.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsReleaseAllWhileIteratingTest, "Recall.Physics.Rollback.ReleaseAllWhileIterating",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsReleaseAllWhileIteratingTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnConstraintBodies(Sim, 200);
	TestTrue(TEXT("Constraint created"), Sim.AddConstraint(Handles[0], Handles[1]));

	// Same loops as ReleasePhysicsObjects.
	const TSet<FRecallPhysicsConstrainHandle> Constrains = Sim.Tracker.GetConstrainRefs();
	for (const FRecallPhysicsConstrainHandle& Constrain : Constrains)
	{
		Sim.RemoveAllConstraints(Constrain.Body1, Constrain.Body2);
	}
	for (auto It = Sim.Tracker.GetBodyRefMap().CreateConstIterator(); It; ++It)
	{
		Sim.Tracker.ReleaseBody(Sim, It.Key());
	}

	TestEqual(TEXT("No body ref left"), Sim.Tracker.GetBodyRefMap().Num(), 0);
	TestEqual(TEXT("No handle left"), Sim.Tracker.GetBodyHandleMap().Num(), 0);
	TestEqual(TEXT("Jolt only owns the floor"), static_cast<int32>(Sim.World.GetNumBodies()), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------------------
// Disabled bodies: Jolt only saves the state of bodies that are in the simulation (BodyManager::SaveState skips bodies
// outside the broad phase). Without saving them ourselves, a rollback lost the position/rotation/velocity of every
// disabled body: a released disabled body came back at its creation position, and a disabled body that moved after the
// save kept its new position.
// -------------------------------------------------------------------------------------------------------------

namespace RecallTestSuite::PhysicsRollback
{
	/** Spawns bodies, lets them fall for a few ticks, and disables DisabledIndex so it leaves the simulation mid-fall. */
	TArray<FRecallPhysicsBodyHandle> SpawnWithDisabledBody(FRecallTestPhysicsSimulation& Sim, const int32 DisabledIndex)
	{
		TArray<FRecallPhysicsBodyHandle> Handles;
		for (int32 Index = 0; Index < 20; ++Index)
		{
			Handles.Add(Sim.SpawnBody(GridPosition(Index)));
		}
		for (int32 Tick = 0; Tick < 5; ++Tick)
		{
			Sim.Step();
		}
		Sim.Tracker.FindBodyRef(Handles[DisabledIndex])->Body->Desactivate();
		for (int32 Tick = 0; Tick < 5; ++Tick)
		{
			Sim.Step();
		}
		return Handles;
	}

	FString FirstStateDiff(const TArray<float>& A, const TArray<float>& B)
	{
		if (A.Num() != B.Num())
		{
			return FString::Printf(TEXT("size %d vs %d"), A.Num(), B.Num());
		}
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			if (A[Index] != B[Index])
			{
				// 7 floats per body: serial, position xyz, velocity xyz.
				return FString::Printf(TEXT("body serial %.0f component %d: %f vs %f"), A[(Index / 7) * 7], Index % 7, A[Index], B[Index]);
			}
		}
		return FString();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsDisabledBodyReleasedTest, "Recall.Physics.Rollback.DisabledBody.Released",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsDisabledBodyReleasedTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnWithDisabledBody(Sim, 6);

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();

	Sim.ReleaseBody(Handles[6]);
	Sim.Step();

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Released disabled body gets its position and velocity back"), FirstStateDiff(Sim.CaptureState(), SavedState), FString());
	TestFalse(TEXT("Restored body is still disabled"), Sim.Tracker.FindBodyRef(Handles[6])->Body->IsEnabled());
	TestEqual(TEXT("Bookkeeping is consistent after restore"), Join(Sim.Validate()), FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsDisabledBodyMovedTest, "Recall.Physics.Rollback.DisabledBody.MovedAfterSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsDisabledBodyMovedTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnWithDisabledBody(Sim, 6);

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();

	// Teleport the disabled body (e.g. gameplay moving a pooled body while it is out of the simulation).
	const JPH::BodyID BodyID(Sim.Tracker.FindBodyRef(Handles[6])->Body->GetBodyID());
	Sim.World.PhysicsSystem->GetBodyInterface().SetPositionAndRotation(BodyID, JPH::RVec3(50, 50, 50), JPH::Quat::sIdentity(), JPH::EActivation::DontActivate);
	Sim.World.PhysicsSystem->GetBodyInterface().SetLinearVelocity(BodyID, JPH::Vec3(1, 2, 3));
	Sim.Step();

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Moved disabled body gets its saved position and velocity back"), FirstStateDiff(Sim.CaptureState(), SavedState), FString());
	TestEqual(TEXT("Bookkeeping is consistent after restore"), Join(Sim.Validate()), FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsDisabledBodyReenabledTest, "Recall.Physics.Rollback.DisabledBody.ReenabledAfterSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsDisabledBodyReenabledTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	FRecallTestPhysicsSimulation Sim;
	const TArray<FRecallPhysicsBodyHandle> Handles = SpawnWithDisabledBody(Sim, 6);

	const FRecallPhysicsSnapshot Snapshot = Sim.Save();
	const TArray<float> SavedState = Sim.CaptureState();

	// Back in the simulation after the save: it falls on.
	Sim.Tracker.FindBodyRef(Handles[6])->Body->Activate();
	for (int32 Tick = 0; Tick < 10; ++Tick)
	{
		Sim.Step();
	}

	Sim.Restore(Snapshot);

	TestEqual(TEXT("Re-enabled body gets its saved position and velocity back"), FirstStateDiff(Sim.CaptureState(), SavedState), FString());
	TestFalse(TEXT("Restored body is disabled again"), Sim.Tracker.FindBodyRef(Handles[6])->Body->IsEnabled());
	TestEqual(TEXT("Bookkeeping is consistent after restore"), Join(Sim.Validate()), FString());

	// Same trajectory as a world that never rolled back once it is enabled again.
	FRecallTestPhysicsSimulation Reference;
	const TArray<FRecallPhysicsBodyHandle> ReferenceHandles = SpawnWithDisabledBody(Reference, 6);
	Sim.Tracker.FindBodyRef(Handles[6])->Body->Activate();
	Reference.Tracker.FindBodyRef(ReferenceHandles[6])->Body->Activate();
	for (int32 Tick = 0; Tick < 10; ++Tick)
	{
		Sim.Step();
		Reference.Step();
	}
	TestEqual(TEXT("Restored world simulates like a world that never rolled back"), FirstStateDiff(Sim.CaptureState(), Reference.CaptureState()), FString());
	return true;
}

// -------------------------------------------------------------------------------------------------------------
// Batch release (URecallBodyFragmentDestructor): FRecallPhysicsBodyTracker::ReleaseBodies must leave the tracker and Jolt
// exactly as one ReleaseBody per handle does, including constraints, disabled bodies, duplicates and invalid handles,
// and a rollback over the batch release must bring everything back.
// -------------------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallPhysicsBatchReleaseTest, "Recall.Physics.Rollback.BatchRelease",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallPhysicsBatchReleaseTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::PhysicsRollback;

	constexpr int32 NumBodies = 300;

	auto Setup = [this](FRecallTestPhysicsSimulation& Sim, TArray<FRecallPhysicsBodyHandle>& OutHandles)
	{
		for (int32 Index = 0; Index < NumBodies; ++Index)
		{
			OutHandles.Add(Sim.SpawnBody(GridPosition(Index)));
		}
		TestTrue(TEXT("Constraint 0-1 created"), Sim.AddConstraint(OutHandles[0], OutHandles[1]));
		TestTrue(TEXT("Constraint 3-4 created"), Sim.AddConstraint(OutHandles[3], OutHandles[4]));
		TestTrue(TEXT("Constraint 7-200 created"), Sim.AddConstraint(OutHandles[7], OutHandles[200]));
		TestTrue(TEXT("Constraint 10-11 created"), Sim.AddConstraint(OutHandles[10], OutHandles[11]));

		// A body that is not in the simulation any more must not be removed from it again.
		Sim.Tracker.FindBodyRef(OutHandles[6])->Body->Desactivate();

		for (int32 Tick = 0; Tick < 5; ++Tick)
		{
			Sim.Step();
		}
	};

	auto BuildReleaseList = [](const TArray<FRecallPhysicsBodyHandle>& Handles)
	{
		TArray<FRecallPhysicsBodyHandle> ToRelease;
		for (int32 Index = 0; Index < Handles.Num(); Index += 3)
		{
			ToRelease.Add(Handles[Index]); // 0, 3, 6 (disabled), ..., one end of the constraints 0-1 and 3-4
		}
		ToRelease.Add(Handles[200]);        // other end of 7-200
		ToRelease.Add(Handles[3]);          // duplicate
		ToRelease.Add(FRecallPhysicsBodyHandle::Invalid());
		return ToRelease;
	};

	FRecallTestPhysicsSimulation PerBody;
	TArray<FRecallPhysicsBodyHandle> PerBodyHandles;
	Setup(PerBody, PerBodyHandles);

	FRecallTestPhysicsSimulation Batch;
	TArray<FRecallPhysicsBodyHandle> BatchHandles;
	Setup(Batch, BatchHandles);

	const FRecallPhysicsSnapshot Snapshot = Batch.Save();
	const TArray<float> SavedState = Batch.CaptureState();
	const FRecallPhysicsSnapshot PerBodySnapshot = PerBody.Save();

	// Reports the first value that differs (7 floats per body: serial, position xyz, velocity xyz).
	auto FirstDiff = [](const TArray<float>& A, const TArray<float>& B)
	{
		if (A.Num() != B.Num())
		{
			return FString::Printf(TEXT("size %d vs %d"), A.Num(), B.Num());
		}
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			if (A[Index] != B[Index])
			{
				return FString::Printf(TEXT("body serial %.0f component %d: %f vs %f"), A[(Index / 7) * 7], Index % 7, A[Index], B[Index]);
			}
		}
		return FString();
	};

	for (const FRecallPhysicsBodyHandle& Handle : BuildReleaseList(PerBodyHandles))
	{
		PerBody.ReleaseBody(Handle);
	}
	Batch.ReleaseBodies(BuildReleaseList(BatchHandles));

	TestEqual(TEXT("Per-body release is consistent"), Join(PerBody.Validate()), FString());
	TestEqual(TEXT("Batch release is consistent"), Join(Batch.Validate()), FString());
	TestTrue(TEXT("Same bodies left"), PerBody.GetSortedHandles() == Batch.GetSortedHandles());
	TestEqual(TEXT("Same constraints left"), Batch.Tracker.GetConstrainRefs().Num(), PerBody.Tracker.GetConstrainRefs().Num());
	TestEqual(TEXT("Only the 10-11 constraint survives"), Batch.Tracker.GetConstrainRefs().Num(), 1);
	TestEqual(TEXT("Same Jolt body count"), static_cast<int32>(Batch.World.GetNumBodies()), static_cast<int32>(PerBody.World.GetNumBodies()));
	TestTrue(TEXT("Same position/velocity for the bodies left"), Batch.CaptureState() == PerBody.CaptureState());

	for (int32 Tick = 0; Tick < 10; ++Tick)
	{
		Batch.Step();
	}
	TestEqual(TEXT("Batch-released world keeps simulating consistently"), Join(Batch.Validate()), FString());

	// Rollback over both releases (the disabled body included, see Recall.Physics.Rollback.DisabledBody).
	PerBody.Restore(PerBodySnapshot);
	Batch.Restore(Snapshot);
	TestEqual(TEXT("Consistent after restoring over a batch release"), Join(Batch.Validate()), FString());
	TestEqual(TEXT("Restoring over a batch release gives the same state as over a per-body release"),
		FirstDiff(Batch.CaptureState(), PerBody.CaptureState()), FString());
	TestTrue(TEXT("Same bodies after restore"), Batch.GetSortedHandles() == PerBody.GetSortedHandles());
	TestEqual(TEXT("State is identical after restoring over a batch release"), FirstDiff(Batch.CaptureState(), SavedState), FString());
	TestEqual(TEXT("Constraints are back after restore"), Batch.Tracker.GetConstrainRefs().Num(), 4);

	// Releasing nothing, or only unknown handles, does nothing.
	const int32 NumBodiesBefore = static_cast<int32>(Batch.World.GetNumBodies());
	Batch.ReleaseBodies({});
	Batch.ReleaseBodies({ FRecallPhysicsBodyHandle::Invalid(), FRecallPhysicsBodyHandle{ 100000 } });
	TestEqual(TEXT("Unknown handles are ignored"), static_cast<int32>(Batch.World.GetNumBodies()), NumBodiesBefore);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
