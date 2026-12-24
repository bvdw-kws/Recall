// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Transform.h"
#include "Entity/RecallTestEntityFragments.h"
#include "Entity/RecallTestEntityManager.h"
#include "MassEntityManager.h"
#include "MassEntityQuery.h"
#include "Math/RandomStream.h"
#include "System/Entity/RecallEntityTracker.h"
#include "System/Entity/RecallMassEntityManagerOps.h"
#include "System/Entity/Snapshot/RecallEntitySnapshotTypes.h"

namespace Recall::EntityTests
{
	/** Smallest chunk size Mass accepts, so a few hundred entities already span several chunks (~85 entities with FragmentA). */
	constexpr int32 SmallChunkMemorySize = 1024;
	constexpr int32 SmallFakeChunkCapacity = 8;

	//----------------------------------------------------------------------//
	// Backends: the same tests run on a standalone Mass entity manager and on the fake
	//----------------------------------------------------------------------//

	class FEntityTestBackend
	{
	public:
		virtual ~FEntityTestBackend() = default;
		virtual const TCHAR* GetName() const = 0;
		virtual IRecallEntityManagerOps& GetOps() = 0;
		/** Archetype created with the backend's test chunk size. */
		virtual FRecallArchetypeId AddArchetype(const FMassArchetypeCompositionDescriptor& Composition) = 0;
		/** Move an entity to another archetype, keeping its handle (what adding a tag does in Mass). */
		virtual void AddTag(const FMassEntityHandle& Entity) = 0;
		virtual FRecallTestEntityManager* GetFake() { return nullptr; }
	};

	class FEntityTestFakeBackend final : public FEntityTestBackend
	{
	public:
		explicit FEntityTestFakeBackend(int32 ChunkCapacity) : Fake(ChunkCapacity) {}

		virtual const TCHAR* GetName() const override { return TEXT("Fake"); }
		virtual IRecallEntityManagerOps& GetOps() override { return Fake; }
		virtual FRecallArchetypeId AddArchetype(const FMassArchetypeCompositionDescriptor& Composition) override { return Fake.FindOrAddArchetype(Composition); }
		virtual void AddTag(const FMassEntityHandle& Entity) override { Fake.AddElementToEntity(Entity, FRecallTestTag::StaticStruct()); }
		virtual FRecallTestEntityManager* GetFake() override { return &Fake; }

		FRecallTestEntityManager Fake;
	};

	class FEntityTestMassBackend final : public FEntityTestBackend
	{
	public:
		/** ChunkMemorySize 0 uses Mass's default chunk size. */
		explicit FEntityTestMassBackend(int32 InChunkMemorySize)
			: EntityManager(MakeShareable(new FMassEntityManager()))
			, ChunkMemorySize(InChunkMemorySize)
		{
			FMassEntityManagerStorageInitParams InitParams;
			InitParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>(); // RestoreEntitySerialNumber needs it
			EntityManager->Initialize(InitParams);
			Ops = MakeUnique<FRecallMassEntityManagerOps>(*EntityManager);
		}

		virtual ~FEntityTestMassBackend() override
		{
			Ops.Reset();
			EntityManager->Deinitialize();
		}

		virtual const TCHAR* GetName() const override { return TEXT("Mass"); }
		virtual IRecallEntityManagerOps& GetOps() override { return *Ops; }
		virtual FRecallArchetypeId AddArchetype(const FMassArchetypeCompositionDescriptor& Composition) override
		{
			FMassArchetypeCreationParams CreationParams;
			CreationParams.ChunkMemorySize = ChunkMemorySize;
			return Ops->FindOrAddArchetypeWithParams(Composition, CreationParams);
		}
		virtual void AddTag(const FMassEntityHandle& Entity) override { EntityManager->AddTagToEntity(Entity, FRecallTestTag::StaticStruct()); }

		TSharedRef<FMassEntityManager> EntityManager;
		TUniquePtr<FRecallMassEntityManagerOps> Ops;
		int32 ChunkMemorySize;
	};

	//----------------------------------------------------------------------//
	// Scene: two archetypes and a few shared fragment values on one backend, plus the tracker under test
	//----------------------------------------------------------------------//

	FMassArchetypeCompositionDescriptor MakeCompositionA()
	{
		FMassArchetypeCompositionDescriptor Composition;
		Composition.Add(FRecallTestFragmentA::StaticStruct());
		Composition.Add(FRecallTestSharedFragment::StaticStruct());
		Composition.Add(FRecallTestConstSharedFragment::StaticStruct());
		return Composition;
	}

	FMassArchetypeCompositionDescriptor MakeCompositionB()
	{
		FMassArchetypeCompositionDescriptor Composition;
		Composition.Add(FRecallTestFragmentA::StaticStruct());
		Composition.Add(FRecallTestFragmentB::StaticStruct());
		return Composition;
	}

	FRecallSharedFragmentValuesSnapshot MakeGroupValues(IRecallEntityManagerOps& Ops, int32 Group, int32 Config = 7)
	{
		FRecallTestSharedFragment Shared;
		Shared.Group = Group;
		FRecallTestConstSharedFragment ConstShared;
		ConstShared.Config = Config;

		FRecallSharedFragmentValuesSnapshot Values;
		Values.SharedFragmentsHashes.Add(Ops.AddSharedFragment(FConstStructView::Make(Shared)));
		Values.ConstSharedFragmentsHashes.Add(Ops.AddConstSharedFragment(FConstStructView::Make(ConstShared)));
		return Values;
	}

	struct FEntityTestScene
	{
		explicit FEntityTestScene(TUniquePtr<FEntityTestBackend> InBackend)
			: Backend(MoveTemp(InBackend))
		{
			ArchA = Backend->AddArchetype(MakeCompositionA());
			ArchB = Backend->AddArchetype(MakeCompositionB());
			Group1 = MakeGroupValues(Ops(), 1);
			Group2 = MakeGroupValues(Ops(), 2);
			Group3 = MakeGroupValues(Ops(), 3);
		}

		IRecallEntityManagerOps& Ops() { return Backend->GetOps(); }
		FString Name(const TCHAR* Step) const { return FString::Printf(TEXT("[%s] %s"), Backend->GetName(), Step); }

		TArray<FMassEntityHandle> Create(FRecallArchetypeId ArchetypeId, const FRecallSharedFragmentValuesSnapshot& Values, int32 Count)
		{
			TArray<FMassEntityHandle> Entities;
			Ops().CreateEntities(ArchetypeId, Values, {}, Count, Entities);
			return Entities;
		}

		TUniquePtr<FEntityTestBackend> Backend;
		FRecallEntityTracker Tracker;
		FRecallArchetypeId ArchA = INDEX_NONE;
		FRecallArchetypeId ArchB = INDEX_NONE;
		FRecallSharedFragmentValuesSnapshot Group1;
		FRecallSharedFragmentValuesSnapshot Group2;
		FRecallSharedFragmentValuesSnapshot Group3;
		FRecallSharedFragmentValuesSnapshot NoShared;
	};

	template<typename TBody>
	void ForEachBackend(TBody&& Body)
	{
		{
			FEntityTestScene Scene(MakeUnique<FEntityTestFakeBackend>(SmallFakeChunkCapacity));
			Body(Scene);
		}
		{
			FEntityTestScene Scene(MakeUnique<FEntityTestMassBackend>(SmallChunkMemorySize));
			Body(Scene);
		}
	}

	void SetA(IRecallEntityManagerOps& Ops, const FMassEntityHandle& Entity, int32 Value)
	{
		FRecallTestFragmentA Fragment;
		Fragment.Value = Value;
		const FInstancedStruct Instance = FInstancedStruct::Make(Fragment);
		Ops.SetEntityFragments(Entity, MakeArrayView(&Instance, 1));
	}

	int32 GetA(IRecallEntityManagerOps& Ops, const FMassEntityHandle& Entity)
	{
		TArray<FInstancedStruct> Fragments;
		Ops.GetEntityFragments(Entity, Fragments);
		for (const FInstancedStruct& Fragment : Fragments)
		{
			if (const FRecallTestFragmentA* FragmentA = Fragment.GetPtr<FRecallTestFragmentA>())
			{
				return FragmentA->Value;
			}
		}
		return INDEX_NONE;
	}

	//----------------------------------------------------------------------//
	// Observable state of a backend, compared before the save and after the restore
	//----------------------------------------------------------------------//

	struct FEntityState
	{
		FRecallEntityLocation Location;
		TArray<FInstancedStruct> Fragments;
	};

	struct FEntityTestState
	{
		TArray<FEntityState> Entities;
		int32 SerialNumberGenerator = 0;
		TMap<uint32, FInstancedStruct> SharedFragments;
		/** Per archetype ID, per chunk: the shared fragment hashes, sorted. */
		TMap<FRecallArchetypeId, TArray<TArray<uint32>>> ChunkValues;
	};

	TArray<uint32> SortedHashes(const FRecallSharedFragmentValuesSnapshot& Values)
	{
		TArray<uint32> Hashes = Values.SharedFragmentsHashes;
		Hashes.Append(Values.ConstSharedFragmentsHashes);
		Hashes.Sort();
		return Hashes;
	}

	FEntityTestState CaptureState(FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();

		FEntityTestState State;
		TArray<FRecallEntityLocation> Locations;
		Ops.GetEntityLocations(Locations, /*bWithIndices*/ true);

		TSet<FRecallArchetypeId> ArchetypeIds = { Scene.ArchA, Scene.ArchB };
		for (const FRecallEntityLocation& Location : Locations)
		{
			FEntityState& EntityState = State.Entities.AddDefaulted_GetRef();
			EntityState.Location = Location;
			Ops.GetEntityFragments(Location.Entity, EntityState.Fragments);
			ArchetypeIds.Add(Location.ArchetypeId);
		}

		for (const FRecallArchetypeId ArchetypeId : ArchetypeIds)
		{
			TArray<TArray<uint32>>& Chunks = State.ChunkValues.Add(ArchetypeId);
			for (int32 ChunkIndex = 0; ChunkIndex < Ops.GetArchetypeChunkCount(ArchetypeId); ChunkIndex++)
			{
				FRecallSharedFragmentValuesSnapshot Values;
				Ops.GetChunkSharedFragments(ArchetypeId, ChunkIndex, Values);
				Chunks.Add(SortedHashes(Values));
			}
		}

		State.SerialNumberGenerator = Ops.GetSerialNumberGenerator();
		Ops.SaveSharedFragments(State.SharedFragments);
		return State;
	}

	/** Expected must be the state at the save: the restore may leave extra (empty) chunks, never fewer. */
	bool TestStatesMatch(FAutomationTestBase& Test, const FString& What, const FEntityTestState& Expected, const FEntityTestState& Actual)
	{
		bool bMatch = Test.TestEqual(What + TEXT(": entity count"), Actual.Entities.Num(), Expected.Entities.Num());

		for (int32 Index = 0; bMatch && Index < Expected.Entities.Num(); Index++)
		{
			const FEntityState& ExpectedEntity = Expected.Entities[Index];
			const FEntityState& ActualEntity = Actual.Entities[Index];
			const FString EntityName = What + TEXT(": ") + ExpectedEntity.Location.Entity.DebugGetDescription();

			bMatch &= Test.TestTrue(EntityName + TEXT(" handle"), ActualEntity.Location.Entity == ExpectedEntity.Location.Entity);
			bMatch &= Test.TestEqual(EntityName + TEXT(" archetype"), ActualEntity.Location.ArchetypeId, ExpectedEntity.Location.ArchetypeId);
			bMatch &= Test.TestEqual(EntityName + TEXT(" chunk"), ActualEntity.Location.ChunkIndex, ExpectedEntity.Location.ChunkIndex);
			bMatch &= Test.TestEqual(EntityName + TEXT(" absolute index"), ActualEntity.Location.AbsoluteIndex, ExpectedEntity.Location.AbsoluteIndex);
			bMatch &= Test.TestTrue(EntityName + TEXT(" fragments"), ActualEntity.Fragments == ExpectedEntity.Fragments);
		}

		bMatch &= Test.TestEqual(What + TEXT(": serial number generator"), Actual.SerialNumberGenerator, Expected.SerialNumberGenerator);
		bMatch &= Test.TestTrue(What + TEXT(": shared fragments"), Actual.SharedFragments.OrderIndependentCompareEqual(Expected.SharedFragments));

		for (const TPair<FRecallArchetypeId, TArray<TArray<uint32>>>& ExpectedArchetype : Expected.ChunkValues)
		{
			const TArray<TArray<uint32>>* ActualChunks = Actual.ChunkValues.Find(ExpectedArchetype.Key);
			if (!Test.TestNotNull(What + TEXT(": archetype chunks"), ActualChunks))
			{
				return false;
			}
			bMatch &= Test.TestTrue(What + TEXT(": chunk count"), ActualChunks->Num() >= ExpectedArchetype.Value.Num());
			for (int32 ChunkIndex = 0; bMatch && ChunkIndex < ExpectedArchetype.Value.Num(); ChunkIndex++)
			{
				bMatch &= Test.TestTrue(FString::Printf(TEXT("%s: archetype %d chunk %d shared fragments"), *What, ExpectedArchetype.Key, ChunkIndex),
					(*ActualChunks)[ChunkIndex] == ExpectedArchetype.Value[ChunkIndex]);
			}
		}

		return bMatch;
	}

	/** Entities of several chunks in both archetypes (on both backends), with distinct fragment values. */
	void PopulateScene(FEntityTestScene& Scene, TArray<FMassEntityHandle>& OutA1, TArray<FMassEntityHandle>& OutA2, TArray<FMassEntityHandle>& OutB)
	{
		OutA1 = Scene.Create(Scene.ArchA, Scene.Group1, 200);
		OutA2 = Scene.Create(Scene.ArchA, Scene.Group2, 40);
		OutB = Scene.Create(Scene.ArchB, Scene.NoShared, 50);

		int32 Value = 1;
		for (const TArray<FMassEntityHandle>* Entities : { &OutA1, &OutA2, &OutB })
		{
			for (const FMassEntityHandle& Entity : *Entities)
			{
				SetA(Scene.Ops(), Entity, Value++);
			}
		}
	}
}

using namespace Recall::EntityTests;

//----------------------------------------------------------------------//
// The fake must behave like Mass
//----------------------------------------------------------------------//

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntityFakeMatchesMassTest, "Recall.Entity.Fake.MatchesMass",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntityFakeMatchesMassTest::RunTest(const FString& Parameters)
{
	// Chunk capacity Mass gives each test composition, measured on a throwaway manager
	auto MeasureMassChunkCapacity = [](const FMassArchetypeCompositionDescriptor& Composition)
	{
		FEntityTestScene Probe(MakeUnique<FEntityTestMassBackend>(SmallChunkMemorySize));
		const FRecallArchetypeId ArchetypeId = Probe.Backend->AddArchetype(Composition);
		const bool bShared = Composition.Contains(FRecallTestSharedFragment::StaticStruct());
		int32 Count = 0;
		while (Probe.Ops().GetArchetypeChunkCount(ArchetypeId) < 2)
		{
			Probe.Create(ArchetypeId, bShared ? Probe.Group1 : Probe.NoShared, 1);
			Count++;
		}
		return Count - 1;
	};

	const int32 CapacityA = MeasureMassChunkCapacity(MakeCompositionA());
	const int32 CapacityB = MeasureMassChunkCapacity(MakeCompositionB());
	AddInfo(FString::Printf(TEXT("Mass chunk capacity: A %d, B %d"), CapacityA, CapacityB));
	// BuildEntities below adds up to 3 entities to a chunk
	if (!TestTrue(FString::Printf(TEXT("Small chunks (Mass chunk capacity: A %d, B %d)"), CapacityA, CapacityB), CapacityA >= 4 && CapacityB >= 4 && CapacityA < 256 && CapacityB < 256))
	{
		return false;
	}

	TUniquePtr<FEntityTestFakeBackend> FakeBackend = MakeUnique<FEntityTestFakeBackend>(SmallFakeChunkCapacity);
	FakeBackend->Fake.ChunkCapacityOverride = [CapacityA, CapacityB](const FMassArchetypeCompositionDescriptor& Composition)
	{
		return Composition.IsEquivalent(MakeCompositionA()) ? CapacityA : CapacityB;
	};
	FRecallTestEntityManager& Fake = FakeBackend->Fake;

	FEntityTestScene FakeScene(MoveTemp(FakeBackend));
	FEntityTestScene MassScene(MakeUnique<FEntityTestMassBackend>(SmallChunkMemorySize));

	// Shared fragment hashes are backend specific: compare them by the order they were registered
	auto Canonical = [](const FEntityTestScene& Scene, const TArray<uint32>& Hashes)
	{
		TArray<int32> Ids;
		for (const uint32 Hash : Hashes)
		{
			const TArray<uint32> Known = { Scene.Group1.SharedFragmentsHashes[0], Scene.Group2.SharedFragmentsHashes[0], Scene.Group3.SharedFragmentsHashes[0], Scene.Group1.ConstSharedFragmentsHashes[0] };
			Ids.Add(Known.Find(Hash));
		}
		Ids.Sort();
		return Ids;
	};

	auto Compare = [&](int32 Step, const TCHAR* Operation)
	{
		const FEntityTestState FakeState = CaptureState(FakeScene);
		const FEntityTestState MassState = CaptureState(MassScene);
		const FString What = FString::Printf(TEXT("Step %d (%s)"), Step, Operation);

		bool bMatch = TestEqual(What + TEXT(": entity count"), FakeState.Entities.Num(), MassState.Entities.Num());
		for (int32 Index = 0; bMatch && Index < MassState.Entities.Num(); Index++)
		{
			const FRecallEntityLocation& FakeLocation = FakeState.Entities[Index].Location;
			const FRecallEntityLocation& MassLocation = MassState.Entities[Index].Location;
			bMatch &= TestTrue(What + TEXT(": entity ") + MassLocation.Entity.DebugGetDescription(),
				FakeLocation.Entity == MassLocation.Entity && FakeLocation.ArchetypeId == MassLocation.ArchetypeId
				&& FakeLocation.ChunkIndex == MassLocation.ChunkIndex && FakeLocation.AbsoluteIndex == MassLocation.AbsoluteIndex);
		}
		bMatch &= TestEqual(What + TEXT(": serial number generator"), FakeState.SerialNumberGenerator, MassState.SerialNumberGenerator);
		for (const FRecallArchetypeId ArchetypeId : { MassScene.ArchA, MassScene.ArchB })
		{
			const TArray<TArray<uint32>>& FakeChunks = FakeState.ChunkValues[ArchetypeId];
			const TArray<TArray<uint32>>& MassChunks = MassState.ChunkValues[ArchetypeId];
			bMatch &= TestEqual(What + TEXT(": chunk count"), FakeChunks.Num(), MassChunks.Num());
			for (int32 ChunkIndex = 0; bMatch && ChunkIndex < MassChunks.Num(); ChunkIndex++)
			{
				bMatch &= TestTrue(FString::Printf(TEXT("%s: archetype %d chunk %d shared fragments"), *What, ArchetypeId, ChunkIndex),
					Canonical(FakeScene, FakeChunks[ChunkIndex]) == Canonical(MassScene, MassChunks[ChunkIndex]));
			}
		}
		return bMatch;
	};

	FRandomStream Random(1234);
	TArray<FMassEntityHandle> Reserved;

	for (int32 Step = 0; Step < 400; Step++)
	{
		const bool bUseA = Random.RandRange(0, 2) != 0;
		const FRecallArchetypeId ArchetypeId = bUseA ? MassScene.ArchA : MassScene.ArchB;
		const int32 Group = Random.RandRange(0, 2);
		auto ValuesOf = [bUseA, Group](const FEntityTestScene& Scene) -> const FRecallSharedFragmentValuesSnapshot&
		{
			return !bUseA ? Scene.NoShared : Group == 0 ? Scene.Group1 : Group == 1 ? Scene.Group2 : Scene.Group3;
		};

		TArray<FRecallEntityLocation> Locations;
		Fake.GetEntityLocations(Locations, true);
		TArray<FMassEntityHandle> Built;
		Algo::Transform(Locations, Built, &FRecallEntityLocation::Entity);

		const TCHAR* Operation = nullptr;
		switch (Random.RandRange(0, 5))
		{
		case 0:
		case 1:
		{
			Operation = TEXT("CreateEntities");
			const int32 Count = Random.RandRange(1, 10);
			TArray<FMassEntityHandle> FakeEntities, MassEntities;
			FakeScene.Ops().CreateEntities(ArchetypeId, ValuesOf(FakeScene), {}, Count, FakeEntities);
			MassScene.Ops().CreateEntities(ArchetypeId, ValuesOf(MassScene), {}, Count, MassEntities);
			TestTrue(TEXT("Same created entities"), FakeEntities == MassEntities);
			break;
		}
		case 2:
		{
			Operation = TEXT("DestroyEntity");
			for (int32 Destroyed = Random.RandRange(1, 4); Destroyed > 0 && Built.Num() > 0; Destroyed--)
			{
				const FMassEntityHandle Entity = Built[Random.RandRange(0, Built.Num() - 1)];
				Built.Remove(Entity);
				FakeScene.Ops().DestroyEntity(Entity);
				MassScene.Ops().DestroyEntity(Entity);
			}
			break;
		}
		case 3:
		{
			Operation = TEXT("ReserveEntity + BuildEntities");
			const int32 Count = Random.RandRange(1, 3);
			TArray<FMassEntityHandle> NewEntities;
			for (int32 Index = 0; Index < Count; Index++)
			{
				const FMassEntityHandle FakeEntity = FakeScene.Ops().ReserveEntity();
				const FMassEntityHandle MassEntity = MassScene.Ops().ReserveEntity();
				TestTrue(TEXT("Same reserved entity"), FakeEntity == MassEntity);
				NewEntities.Add(MassEntity);
			}

			if (Random.FRand() < 0.3f)
			{
				Reserved.Append(NewEntities); // Built or released later
				break;
			}

			// The restore only builds into a chunk that has room and equivalent values, or is empty
			const int32 ChunkCount = Fake.GetArchetypeChunkCount(ArchetypeId);
			int32 ChunkIndex = Random.RandRange(0, ChunkCount);
			if (ChunkIndex < ChunkCount)
			{
				FRecallSharedFragmentValuesSnapshot ChunkValues;
				Fake.GetChunkSharedFragments(ArchetypeId, ChunkIndex, ChunkValues);
				const int32 EntityCount = Fake.GetChunkEntityCount(ArchetypeId, ChunkIndex);
				const bool bCanBuild = EntityCount == 0
					|| (EntityCount + Count <= Fake.GetChunkCapacity(ArchetypeId) && SortedHashes(ChunkValues) == SortedHashes(ValuesOf(FakeScene)));
				ChunkIndex = bCanBuild ? ChunkIndex : ChunkCount;
			}
			FakeScene.Ops().BuildEntities(ArchetypeId, ChunkIndex, ValuesOf(FakeScene), NewEntities);
			MassScene.Ops().BuildEntities(ArchetypeId, ChunkIndex, ValuesOf(MassScene), NewEntities);
			break;
		}
		case 4:
		{
			Operation = TEXT("ReleaseReservedEntity");
			if (Reserved.Num() > 0)
			{
				const FMassEntityHandle Entity = Reserved[Random.RandRange(0, Reserved.Num() - 1)];
				Reserved.Remove(Entity);
				FakeScene.Ops().ReleaseReservedEntity(Entity);
				MassScene.Ops().ReleaseReservedEntity(Entity);
			}
			break;
		}
		case 5:
		{
			Operation = TEXT("EnsureChunkSharedFragments");
			const int32 ChunkIndex = Random.RandRange(0, Fake.GetArchetypeChunkCount(ArchetypeId) + 1);
			FakeScene.Ops().EnsureChunkSharedFragments(ArchetypeId, ChunkIndex, ValuesOf(FakeScene));
			MassScene.Ops().EnsureChunkSharedFragments(ArchetypeId, ChunkIndex, ValuesOf(MassScene));
			break;
		}
		default:
			checkNoEntry();
		}

		if (!Compare(Step, Operation))
		{
			return false;
		}
	}

	// Destroy every built entity (reserved ones are left alone) then reuse the indices
	FakeScene.Ops().DestroyAllEntities();
	MassScene.Ops().DestroyAllEntities();
	TArray<FMassEntityHandle> FakeEntities, MassEntities;
	FakeScene.Ops().CreateEntities(MassScene.ArchA, FakeScene.Group1, {}, 20, FakeEntities);
	MassScene.Ops().CreateEntities(MassScene.ArchA, MassScene.Group1, {}, 20, MassEntities);
	TestTrue(TEXT("Same entities after DestroyAllEntities"), FakeEntities == MassEntities);
	return Compare(-1, TEXT("DestroyAllEntities + CreateEntities"));
}

//----------------------------------------------------------------------//
// Snapshot save/restore (each test runs on the fake and on Mass)
//----------------------------------------------------------------------//

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotRoundTripTest, "Recall.Entity.Snapshot.RoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotRoundTripTest::RunTest(const FString& Parameters)
{
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();
		TArray<FMassEntityHandle> A1, A2, B;
		PopulateScene(Scene, A1, A2, B);

		FRecallEntityManagerSnapshot Snapshot;
		Scene.Tracker.Save(Ops, Snapshot);
		const FEntityTestState Saved = CaptureState(Scene);
		TestEqual(Scene.Name(TEXT("EntityCount")), Snapshot.EntityCount, A1.Num() + A2.Num() + B.Num());

		// Change everything that can change between two frames
		for (const FMassEntityHandle& Entity : A1)
		{
			SetA(Ops, Entity, -1);
		}
		Ops.DestroyEntity(A1[3]);   // Middle of a chunk: the last entity of the chunk moves into the hole
		Ops.DestroyEntity(A1[10]);
		Ops.DestroyEntity(A1[150]);
		Ops.DestroyEntity(A2[0]);   // First entity of a chunk
		Ops.DestroyEntity(B.Last()); // Last entity of a chunk
		Scene.Backend->AddTag(A1[5]); // Archetype change
		Scene.Backend->AddTag(B[0]);
		const TArray<FMassEntityHandle> NewA = Scene.Create(Scene.ArchA, Scene.Group1, 100);
		const TArray<FMassEntityHandle> NewB = Scene.Create(Scene.ArchB, Scene.NoShared, 3);
		const TArray<FMassEntityHandle> NewGroup = Scene.Create(Scene.ArchA, Scene.Group3, 4);

		Scene.Tracker.Restore(Ops, Snapshot);

		TestStatesMatch(*this, Scene.Name(TEXT("Restored")), Saved, CaptureState(Scene));
		for (const TArray<FMassEntityHandle>* Created : { &NewA, &NewB, &NewGroup })
		{
			for (const FMassEntityHandle& Entity : *Created)
			{
				// The index may be reused by a restored entity, never with the same serial number
				TestFalse(Scene.Name(TEXT("Entity created after the save is destroyed")), Ops.IsEntityValid(Entity));
			}
		}
		TestEqual(Scene.Name(TEXT("Restored fragment value")), GetA(Ops, A1[3]), 4);

		// Saving again gives the same snapshot
		FRecallEntityManagerSnapshot SecondSnapshot;
		Scene.Tracker.Save(Ops, SecondSnapshot);
		TestEqual(Scene.Name(TEXT("Second save EntityCount")), SecondSnapshot.EntityCount, Snapshot.EntityCount);
		TestEqual(Scene.Name(TEXT("Second save LastEntityIndex")), SecondSnapshot.LastEntityIndex, Snapshot.LastEntityIndex);
		TestEqual(Scene.Name(TEXT("Second save archetypes")), SecondSnapshot.ArchetypeSnapshots.Num(), Snapshot.ArchetypeSnapshots.Num());
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotStaticEntitiesTest, "Recall.Entity.Snapshot.StaticEntities",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotStaticEntitiesTest::RunTest(const FString& Parameters)
{
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();

		Scene.Tracker.BeginStaticEntities(Ops);
		TArray<FMassEntityHandle> Static;
		for (int32 Index = 0; Index < 5; Index++)
		{
			const int32 SerialNumber = Scene.Tracker.AddStaticEntity();
			const FMassEntityHandle Entity = Scene.Create(Scene.ArchA, Scene.Group1, 1)[0];
			TestEqual(Scene.Name(TEXT("Static serial number")), Entity.SerialNumber, SerialNumber);
			SetA(Ops, Entity, 100 + Index);
			Static.Add(Entity);
		}
		TArray<FMassEntityHandle> Dynamic = Scene.Create(Scene.ArchA, Scene.Group1, 10);
		for (int32 Index = 0; Index < Dynamic.Num(); Index++)
		{
			SetA(Ops, Dynamic[Index], Index);
		}

		for (const FMassEntityHandle& Entity : Static)
		{
			TestTrue(Scene.Name(TEXT("IsStaticEntity")), Scene.Tracker.IsStaticEntity(Entity));
		}
		TestFalse(Scene.Name(TEXT("Dynamic IsStaticEntity")), Scene.Tracker.IsStaticEntity(Dynamic[0]));

		FRecallTestEntityManager* Fake = Scene.Backend->GetFake();
		if (Fake)
		{
			Fake->Calls.Reset();
		}
		FRecallEntityManagerSnapshot Snapshot;
		Scene.Tracker.Save(Ops, Snapshot);
		if (Fake)
		{
			TestEqual(Scene.Name(TEXT("Only dynamic entities are read")), Fake->Calls.GetEntityFragments.load(), Dynamic.Num());
		}
		const FEntityTestState Saved = CaptureState(Scene);

		// Static entities are never restored: a change to one stays
		SetA(Ops, Static[2], -2);
		Ops.DestroyEntity(Dynamic[1]);
		Ops.DestroyEntity(Dynamic[7]);
		Scene.Create(Scene.ArchA, Scene.Group1, 3);

		Scene.Tracker.Restore(Ops, Snapshot);

		for (int32 Index = 0; Index < Static.Num(); Index++)
		{
			TestTrue(Scene.Name(TEXT("Static entity kept")), Ops.IsEntityValid(Static[Index]));
			TestEqual(Scene.Name(TEXT("Static entity not restored")), GetA(Ops, Static[Index]), Index == 2 ? -2 : 100 + Index);
		}
		SetA(Ops, Static[2], 102);
		TestStatesMatch(*this, Scene.Name(TEXT("Restored")), Saved, CaptureState(Scene));
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotEmptyChunkTest, "Recall.Entity.Snapshot.EmptyChunkSharedFragments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotEmptyChunkTest::RunTest(const FString& Parameters)
{
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();

		Scene.Create(Scene.ArchA, Scene.Group1, 1);                                           // Chunk 0
		const FMassEntityHandle Group2Entity = Scene.Create(Scene.ArchA, Scene.Group2, 1)[0]; // Chunk 1
		Scene.Create(Scene.ArchA, Scene.Group3, 1);                                           // Chunk 2
		// Chunk 1 is empty, it keeps the Group2 values (only trailing empty chunks are removed)
		Ops.DestroyEntity(Group2Entity);
		TestEqual(Scene.Name(TEXT("Empty chunk kept")), Ops.GetArchetypeChunkCount(Scene.ArchA), 3);

		FRecallEntityManagerSnapshot Snapshot;
		Scene.Tracker.Save(Ops, Snapshot);
		const FEntityTestState Saved = CaptureState(Scene);

		// Another frame reuses the empty chunk for other values
		Ops.EnsureChunkSharedFragments(Scene.ArchA, 1, Scene.Group3);
		FRecallSharedFragmentValuesSnapshot Changed;
		Ops.GetChunkSharedFragments(Scene.ArchA, 1, Changed);
		TestTrue(Scene.Name(TEXT("Empty chunk took other values")), SortedHashes(Changed) == SortedHashes(Scene.Group3));
		Scene.Create(Scene.ArchA, Scene.Group1, 2); // And a new chunk at the end

		Scene.Tracker.Restore(Ops, Snapshot);
		TestStatesMatch(*this, Scene.Name(TEXT("Restored")), Saved, CaptureState(Scene));

		// So the next Group2 entity goes to the same chunk on every client
		const FMassEntityHandle NewGroup2Entity = Scene.Create(Scene.ArchA, Scene.Group2, 1)[0];
		int32 AbsoluteIndex = INDEX_NONE, ChunkIndex = INDEX_NONE;
		Ops.GetEntityIndexInArchetype(NewGroup2Entity, Scene.ArchA, AbsoluteIndex, ChunkIndex);
		TestEqual(Scene.Name(TEXT("Group2 entity chunk")), ChunkIndex, 1);
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotSharedAndSerialTest, "Recall.Entity.Snapshot.SharedFragmentsAndSerialNumber",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotSharedAndSerialTest::RunTest(const FString& Parameters)
{
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();
		TArray<FMassEntityHandle> A1, A2, B;
		PopulateScene(Scene, A1, A2, B);

		FRecallEntityManagerSnapshot Snapshot;
		Scene.Tracker.Save(Ops, Snapshot);
		const FEntityTestState Saved = CaptureState(Scene);
		TestEqual(Scene.Name(TEXT("Saved serial number generator")), Snapshot.SerialNumberGenerator, Saved.SerialNumberGenerator);

		// Change a shared fragment value and the serial numbers
		FRecallTestSharedFragment ChangedValue;
		ChangedValue.Group = 100;
		TMap<uint32, FInstancedStruct> ChangedShared = Saved.SharedFragments;
		ChangedShared[Scene.Group1.SharedFragmentsHashes[0]] = FInstancedStruct::Make(ChangedValue);
		Ops.RestoreSharedFragments(ChangedShared);
		Scene.Create(Scene.ArchB, Scene.NoShared, 2);
		Scene.Create(Scene.ArchB, Scene.NoShared, 2);
		TestNotEqual(Scene.Name(TEXT("Serial number generator changed")), Ops.GetSerialNumberGenerator(), Saved.SerialNumberGenerator);

		Scene.Tracker.Restore(Ops, Snapshot);
		TestStatesMatch(*this, Scene.Name(TEXT("Restored")), Saved, CaptureState(Scene));
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotReservedEntitiesTest, "Recall.Entity.Snapshot.ReservedEntitiesReleased",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotReservedEntitiesTest::RunTest(const FString& Parameters)
{
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();

		// Holes in the entity indices at the save
		const TArray<FMassEntityHandle> Entities = Scene.Create(Scene.ArchA, Scene.Group1, 20);
		for (const int32 Index : { 2, 5, 6, 13 })
		{
			Ops.DestroyEntity(Entities[Index]);
		}

		FRecallEntityManagerSnapshot Snapshot;
		Scene.Tracker.Save(Ops, Snapshot);
		const FEntityTestState Saved = CaptureState(Scene);
		const FMassEntityHandle NextEntityAtSave = Scene.Create(Scene.ArchB, Scene.NoShared, 1)[0];

		// Everything destroyed, so the restore reserves every index up to the last one
		Ops.DestroyAllEntities();
		Scene.Create(Scene.ArchB, Scene.NoShared, 25);

		Scene.Tracker.Restore(Ops, Snapshot);
		const FEntityTestState Restored = CaptureState(Scene);
		TestStatesMatch(*this, Scene.Name(TEXT("Restored")), Saved, Restored);

		// No reserved entity left and the free indices are back in the same order: the next entity is the same as after the save
		const FMassEntityHandle NextEntityAfterRestore = Scene.Create(Scene.ArchB, Scene.NoShared, 1)[0];
		TestTrue(Scene.Name(TEXT("Same next entity")), NextEntityAfterRestore == NextEntityAtSave);
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotIdempotentTest, "Recall.Entity.Snapshot.Idempotent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotIdempotentTest::RunTest(const FString& Parameters)
{
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();
		TArray<FMassEntityHandle> A1, A2, B;
		PopulateScene(Scene, A1, A2, B);

		FRecallEntityManagerSnapshot Snapshot;
		Scene.Tracker.Save(Ops, Snapshot);
		const FEntityTestState Saved = CaptureState(Scene);

		FRecallTestEntityManager* Fake = Scene.Backend->GetFake();
		if (Fake)
		{
			Fake->Calls.Reset();
		}

		// Nothing changed: only the fragments are written back, no entity is destroyed or rebuilt
		Scene.Tracker.Restore(Ops, Snapshot);
		TestStatesMatch(*this, Scene.Name(TEXT("Restore without change")), Saved, CaptureState(Scene));
		if (Fake)
		{
			TestEqual(Scene.Name(TEXT("No entity destroyed")), Fake->Calls.DestroyEntity.load(), 0);
			TestEqual(Scene.Name(TEXT("No entity rebuilt")), Fake->Calls.BuiltEntities.load(), 0);
			TestEqual(Scene.Name(TEXT("Fragments written back")), Fake->Calls.SetEntityFragments.load(), Saved.Entities.Num());
		}

		Ops.DestroyEntity(A1[4]);
		Scene.Create(Scene.ArchA, Scene.Group2, 3);
		Scene.Tracker.Restore(Ops, Snapshot);
		Scene.Tracker.Restore(Ops, Snapshot);
		TestStatesMatch(*this, Scene.Name(TEXT("Restored twice")), Saved, CaptureState(Scene));
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotReusedTest, "Recall.Entity.Snapshot.Reused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotReusedTest::RunTest(const FString& Parameters)
{
	// The rollback saves in the snapshots of older frames to reuse their memory, nothing of the old frame can remain
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();
		TArray<FMassEntityHandle> A1, A2, B;
		PopulateScene(Scene, A1, A2, B);

		FRecallEntityManagerSnapshot ReusedSnapshot;
		Scene.Tracker.Save(Ops, ReusedSnapshot);

		auto SaveAndCompare = [&](const TCHAR* What)
		{
			FRecallEntityManagerSnapshot NewSnapshot;
			Scene.Tracker.Save(Ops, NewSnapshot);
			Scene.Tracker.Save(Ops, ReusedSnapshot);
			TestTrue(Scene.Name(What), FRecallEntityManagerSnapshot::StaticStruct()->CompareScriptStruct(&ReusedSnapshot, &NewSnapshot, PPF_None));
		};

		// Fewer entities and chunks, the last entity index is smaller
		for (int32 Index = 20; Index < A1.Num(); Index++)
		{
			Ops.DestroyEntity(A1[Index]);
		}
		for (const FMassEntityHandle& Entity : B)
		{
			Ops.DestroyEntity(Entity);
		}
		SaveAndCompare(TEXT("Fewer entities"));

		// Other archetypes at the same place in the snapshot
		for (int32 Index = 0; Index < 20; Index++)
		{
			SetA(Ops, A1[Index], -Index);
			Scene.Backend->AddTag(A1[Index]);
		}
		SaveAndCompare(TEXT("Archetype changed"));

		Scene.Create(Scene.ArchB, Scene.NoShared, 120);
		Scene.Create(Scene.ArchA, Scene.Group3, 60);
		SaveAndCompare(TEXT("More entities"));
		const FEntityTestState Saved = CaptureState(Scene);

		Ops.DestroyEntity(A2[4]);
		Scene.Create(Scene.ArchA, Scene.Group1, 30);
		Scene.Tracker.Restore(Ops, ReusedSnapshot);
		TestStatesMatch(*this, Scene.Name(TEXT("Restored from the reused snapshot")), Saved, CaptureState(Scene));
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntityTrackerRegistryTest, "Recall.Entity.Tracker.ControllerRegistry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntityTrackerRegistryTest::RunTest(const FString& Parameters)
{
	ForEachBackend([this](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();
		FRecallEntityTracker& Tracker = Scene.Tracker;
		const TArray<FMassEntityHandle> Entities = Scene.Create(Scene.ArchA, Scene.Group1, 3);
		SetA(Ops, Entities[1], 42);

		Tracker.RegisterControllerEntity(TEXT("PlayerB"), Entities[1], nullptr);
		Tracker.RegisterControllerEntity(TEXT("PlayerA"), Entities[0], nullptr);
		Tracker.AddBuiltEntityConfig(FSoftObjectPath(TEXT("/Game/Test/Config.Config")));
		Tracker.AddBuiltEntityConfig(FSoftObjectPath(TEXT("/Game/Test/Config.Config")));

		TestTrue(Scene.Name(TEXT("Controller IDs sorted")), Tracker.GetControllerIDs() == TArray<FString>({ TEXT("PlayerA"), TEXT("PlayerB") }));
		TestTrue(Scene.Name(TEXT("Controller entities in ID order")), Tracker.GetControllerEntities() == TArray<FMassEntityHandle>({ Entities[0], Entities[1] }));
		TestEqual(Scene.Name(TEXT("Built configs unique")), Tracker.GetRegistry().BuiltEntityConfigs.Num(), 1);
		FString Owner;
		TestTrue(Scene.Name(TEXT("FindOwnerControllerId")), Tracker.FindOwnerControllerId(Entities[1], Owner) && Owner == TEXT("PlayerB"));
		TestEqual(Scene.Name(TEXT("Controller entity data")), Tracker.GetControllerEntityData(Ops, TEXT("PlayerB")).FragmentInstanceList.Num(), 1);

		FRecallEntityManagerSnapshot Snapshot;
		Tracker.Save(Ops, Snapshot);

		Tracker.UnregisterControllerEntity(TEXT("PlayerA"));
		Tracker.RegisterControllerEntity(TEXT("PlayerC"), Entities[2], nullptr);
		TestFalse(Scene.Name(TEXT("Unregistered")), Tracker.HasControllerOwnedEntity(TEXT("PlayerA")));

		Tracker.Restore(Ops, Snapshot);
		TestTrue(Scene.Name(TEXT("Registry restored")), Tracker.GetControllerIDs() == TArray<FString>({ TEXT("PlayerA"), TEXT("PlayerB") }));
		FMassEntityHandle Entity;
		TestTrue(Scene.Name(TEXT("FindControllerOwnedEntity")), Tracker.FindControllerOwnedEntity(TEXT("PlayerA"), Entity) && Entity == Entities[0]);
		TestEqual(Scene.Name(TEXT("Controller count")), Tracker.GetControllerCount(), 2);

		// Reset forgets everything
		Tracker.Reset(Ops);
		TArray<FRecallEntityLocation> Locations;
		Ops.GetEntityLocations(Locations, false);
		TestEqual(Scene.Name(TEXT("Reset destroys every entity")), Locations.Num(), 0);
		TestEqual(Scene.Name(TEXT("Reset serial number generator")), Ops.GetSerialNumberGenerator(), 1);
		TestEqual(Scene.Name(TEXT("Reset registry")), Tracker.GetControllerCount(), 0);
		TestEqual(Scene.Name(TEXT("Reset static entities")), Tracker.GetLastStaticEntitySerialNumber(), 0);
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntityFreeIndexOrderTest, "Recall.Entity.FreeIndexOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntityFreeIndexOrderTest::RunTest(const FString& Parameters)
{
	// The freed entity indices have to be reused in the same order on every client, whatever the order they were freed in
	FEntityTestScene Scene(MakeUnique<FEntityTestMassBackend>(0));
	IRecallEntityManagerOps& Ops = Scene.Ops();
	FRandomStream Random(42);

	TArray<FMassEntityHandle> Entities = Scene.Create(Scene.ArchB, Scene.NoShared, 200);
	for (int32 Index = Entities.Num() - 1; Index > 0; Index--)
	{
		Entities.Swap(Index, Random.RandRange(0, Index));
	}

	TArray<int32> FreedIndices;
	for (int32 Index = 0; Index < 150; Index++)
	{
		FreedIndices.Add(Entities[Index].Index);
		Ops.DestroyEntity(Entities[Index]);
	}
	FreedIndices.Sort();

	for (const int32 FreedIndex : FreedIndices)
	{
		const FMassEntityHandle Entity = Ops.ReserveEntity();
		if (!TestEqual(TEXT("Smallest free index first"), Entity.Index, FreedIndex))
		{
			break;
		}
	}
	return true;
}

//----------------------------------------------------------------------//
// Performance: the loop to iterate on the save/restore cost
//----------------------------------------------------------------------//

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntitySnapshotPerformanceTest, "Recall.Entity.Snapshot.Performance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallEntitySnapshotPerformanceTest::RunTest(const FString& Parameters)
{
	constexpr int32 EntityCount = 10000;
	constexpr int32 Iterations = 50;
	constexpr int32 ChurnCount = EntityCount / 10;
	constexpr double MaxMilliseconds = 1000.0; // Loose bound: only catches a pathological regression

	auto Run = [&](FEntityTestScene& Scene)
	{
		IRecallEntityManagerOps& Ops = Scene.Ops();
		FRandomStream Random(42);

		TArray<FMassEntityHandle> Entities = Scene.Create(Scene.ArchA, Scene.Group1, EntityCount * 4 / 10);
		Entities.Append(Scene.Create(Scene.ArchA, Scene.Group2, EntityCount * 3 / 10));
		Entities.Append(Scene.Create(Scene.ArchB, Scene.NoShared, EntityCount * 3 / 10));
		for (const FMassEntityHandle& Entity : Entities)
		{
			SetA(Ops, Entity, Random.RandRange(0, 1000));
		}

		FRecallEntityManagerSnapshot Snapshot;
		TArray<double> SaveTimes, RestoreTimes, ChurnRestoreTimes;
		for (int32 Iteration = 0; Iteration < Iterations; Iteration++)
		{
			const double SaveStart = FPlatformTime::Seconds();
			Scene.Tracker.Save(Ops, Snapshot);
			SaveTimes.Add(FPlatformTime::Seconds() - SaveStart);

			const double RestoreStart = FPlatformTime::Seconds();
			Scene.Tracker.Restore(Ops, Snapshot);
			RestoreTimes.Add(FPlatformTime::Seconds() - RestoreStart);

			// A rollback after a few frames of gameplay: entities destroyed and created
			for (int32 Index = 0; Index < ChurnCount; Index++)
			{
				const FMassEntityHandle& Entity = Entities[Random.RandRange(0, Entities.Num() - 1)];
				if (Ops.IsEntityValid(Entity))
				{
					Ops.DestroyEntity(Entity);
				}
			}
			Scene.Create(Scene.ArchA, Scene.Group1, ChurnCount / 2);
			Scene.Create(Scene.ArchB, Scene.NoShared, ChurnCount / 2);

			const double ChurnStart = FPlatformTime::Seconds();
			Scene.Tracker.Restore(Ops, Snapshot);
			ChurnRestoreTimes.Add(FPlatformTime::Seconds() - ChurnStart);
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
		AddInfo(FString::Printf(TEXT("[%s] %d entities, median: Save %.3f ms, Restore (no change) %.3f ms, Restore (%d destroyed/created) %.3f ms"),
			Scene.Backend->GetName(), EntityCount, SaveMs, RestoreMs, ChurnCount, ChurnRestoreMs));

		TestTrue(Scene.Name(TEXT("Save time")), SaveMs < MaxMilliseconds);
		TestTrue(Scene.Name(TEXT("Restore time")), RestoreMs < MaxMilliseconds);
		TestTrue(Scene.Name(TEXT("Churn restore time")), ChurnRestoreMs < MaxMilliseconds);
	};

	{
		FEntityTestScene Scene(MakeUnique<FEntityTestFakeBackend>(1024));
		Run(Scene);
	}
	{
		FEntityTestScene Scene(MakeUnique<FEntityTestMassBackend>(0)); // Mass's default chunk size
		Run(Scene);
	}
	return true;
}

//----------------------------------------------------------------------//
// Recall.Entity.Query.ArchetypeOrder
//----------------------------------------------------------------------//
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallEntityQueryArchetypeOrderTest, "Recall.Entity.Query.ArchetypeOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRecallEntityQueryArchetypeOrderTest::RunTest(const FString& Parameters)
{
	using namespace Recall::EntityTests;

	// Archetypes with FragmentA, one per combination of the other elements. Most have the same fragments and size.
	constexpr int32 ArchetypeCount = 1 << 4;
	const auto MakeComposition = [](const int32 Mask)
	{
		FMassArchetypeCompositionDescriptor Composition;
		Composition.Add(FRecallTestFragmentA::StaticStruct());
		if (Mask & 1) { Composition.Add(FRecallTestTag::StaticStruct()); }
		if (Mask & 2) { Composition.Add(FRecallTestSharedFragment::StaticStruct()); }
		if (Mask & 4) { Composition.Add(FRecallTestConstSharedFragment::StaticStruct()); }
		if (Mask & 8) { Composition.Add(FRecallTestFragmentB::StaticStruct()); }
		return Composition;
	};

	// Order of the archetypes in a query, as masks. The query is updated every CacheInterval new archetypes.
	const auto GetQueryOrder = [&MakeComposition](const TConstArrayView<int32> CreationOrder, const int32 CacheInterval)
	{
		FEntityTestMassBackend Backend(SmallChunkMemorySize);
		FMassEntityQuery Query(Backend.EntityManager);
		Query.AddRequirement<FRecallTestFragmentA>(EMassFragmentAccess::ReadOnly);

		TMap<FMassArchetypeHandle, int32> MaskByArchetype;
		for (int32 Index = 0; Index < CreationOrder.Num(); ++Index)
		{
			const int32 Mask = CreationOrder[Index];
			MaskByArchetype.Add(Backend.EntityManager->CreateArchetype(MakeComposition(Mask)), Mask);
			if ((Index + 1) % CacheInterval == 0)
			{
				Query.CacheArchetypes();
			}
		}
		Query.CacheArchetypes();

		TArray<int32> Order;
		Algo::Transform(Query.GetArchetypes(), Order, [&MaskByArchetype](const FMassArchetypeHandle& Archetype)
		{
			return MaskByArchetype.FindRef(Archetype, INDEX_NONE);
		});
		return Order;
	};

	TArray<int32> CreationOrder;
	for (int32 Mask = 0; Mask < ArchetypeCount; ++Mask)
	{
		CreationOrder.Add(Mask);
	}
	const TArray<int32> Expected = GetQueryOrder(CreationOrder, ArchetypeCount);
	TestEqual(TEXT("Every archetype is in the query"), TSet<int32>(Expected).Num(), ArchetypeCount);

	FRandomStream Random(1234);
	for (const int32 CacheInterval : { 1, 3, ArchetypeCount })
	{
		for (int32 Index = CreationOrder.Num() - 1; Index > 0; --Index)
		{
			CreationOrder.Swap(Index, Random.RandRange(0, Index));
		}
		TestTrue(FString::Printf(TEXT("Same order when created in another order, updated every %d archetypes"), CacheInterval),
			GetQueryOrder(CreationOrder, CacheInterval) == Expected);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
