// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "System/Entity/RecallEntityTracker.h"

#include "Algo/Transform.h"
#include "Async/ParallelFor.h"
#include "System/Entity/RecallEntityManagerOps.h"
#include "System/Entity/Snapshot/RecallEntitySnapshotTypes.h"

namespace Recall::Entity
{
	/** Copying an entity is short, do not wake up a thread for a few of them. */
	static constexpr int32 EntitiesPerBatch = 8;
}

//----------------------------------------------------------------------//
// Snapshot
//----------------------------------------------------------------------//

void FRecallEntityTracker::Save(IRecallEntityManagerOps& Ops, FRecallEntityManagerSnapshot& OutSnapshot)
{
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Save_EntityRegistry);
		OutSnapshot.EntityRegistry = Registry;
	}

	SaveCache.ResetCache();
	SaveEntities(Ops, OutSnapshot);
}

void FRecallEntityTracker::Restore(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot)
{
	RestoreCache.ResetCache();
	RestoreEntities(Ops, Snapshot);

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_EntityRegistry);
		Registry = Snapshot.EntityRegistry;
	}
}

void FRecallEntityTracker::Reset(IRecallEntityManagerOps& Ops)
{
	Ops.DestroyAllEntities();
	Ops.ResetSharedFragments();
	Ops.SetSerialNumberGenerator(1);

	Registry = FRecallEntityRegistry();
	LastStaticEntitySerialNumber = 0;
}

//----------------------------------------------------------------------//
// Save
//----------------------------------------------------------------------//

void FRecallEntityTracker::SaveEntities(IRecallEntityManagerOps& Ops, FRecallEntityManagerSnapshot& OutSnapshot)
{
	TArray<FRecallEntityLocation>& EntityLocations = SaveCache.EntityLocations;
	TMap<FRecallArchetypeId, FRecallArchetypeSaveCache>& ArchetypeCacheMap = SaveCache.ArchetypeCacheMap;
	TArray<FRecallArchetypeId>& ArchetypeIds = SaveCache.ArchetypeIds;

	{
		QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Save_GetEntityLocations);
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Save_GetEntityLocations);
		Ops.GetEntityLocations(EntityLocations, /*bWithIndices*/ true);
	}

	// The snapshot can hold the data of an older frame, everything has to be overwritten.
	OutSnapshot.SerialNumberGenerator = Ops.GetSerialNumberGenerator();
	OutSnapshot.EntityCount = EntityLocations.Num();
	OutSnapshot.LastEntityIndex = INDEX_NONE;

	// Cache our entities first so we know the size of the arrays, and we can order them by absolute index.
	{
		// Scope the whole loop, never per entity: a per-entity scope costs more than the loop body.
		QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Save_CacheArchetypes);
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Save_CacheArchetypes);

		// Entities of the same archetype are often contiguous, so remember the last cache to skip the map lookup.
		// The pointer is only kept while no new archetype is added: FindOrAdd can reallocate the map.
		FRecallArchetypeId LastArchetypeId = INDEX_NONE;
		FRecallArchetypeSaveCache* LastArchetypeCache = nullptr;

		for (const FRecallEntityLocation& EntityLocation : EntityLocations)
		{
			if (LastArchetypeCache == nullptr || EntityLocation.ArchetypeId != LastArchetypeId)
			{
				LastArchetypeCache = &ArchetypeCacheMap.FindOrAdd(EntityLocation.ArchetypeId);
				LastArchetypeId = EntityLocation.ArchetypeId;

				if (LastArchetypeCache->Entities.Num() == 0) // New archetype
				{
					ArchetypeIds.Add(EntityLocation.ArchetypeId);
				}
			}

			FRecallEntitySaveCache& EntityCache = LastArchetypeCache->Entities.AddDefaulted_GetRef();
			EntityCache.Entity = EntityLocation.Entity;
			EntityCache.AbsoluteIndex = EntityLocation.AbsoluteIndex;
			EntityCache.ChunkIndex = EntityLocation.ChunkIndex;

			OutSnapshot.LastEntityIndex = FMath::Max(EntityLocation.Entity.Index, OutSnapshot.LastEntityIndex);
		}
	}

	// Building the composition of an archetype from its types is slow, and it never changes
	TArray<TOptional<FRecallArchetypeCompositionSnapshot>>& ArchetypeCompositions = SaveCache.ArchetypeCompositions;
	for (const FRecallArchetypeId ArchetypeId : ArchetypeIds)
	{
		if (!ArchetypeCompositions.IsValidIndex(ArchetypeId))
		{
			ArchetypeCompositions.SetNum(ArchetypeId + 1);
		}

		TOptional<FRecallArchetypeCompositionSnapshot>& Composition = ArchetypeCompositions[ArchetypeId];
		if (!Composition.IsSet())
		{
			Composition.Emplace().Set(Ops.GetArchetypeComposition(ArchetypeId));
		}
	}

	// Save our entities by using the cache as reference.
	OutSnapshot.ArchetypeSnapshots.SetNum(ArchetypeIds.Num());

	ParallelFor(ArchetypeIds.Num(), [this, &Ops, &ArchetypeIds, &ArchetypeCacheMap, &OutSnapshot](int32 Index)
	{
		const FRecallArchetypeId ArchetypeId = ArchetypeIds[Index];
		FRecallArchetypeSaveCache& ArchetypeCache = ArchetypeCacheMap[ArchetypeId];
		FRecallArchetypeSnapshot& ArchetypeSnapshot = OutSnapshot.ArchetypeSnapshots[Index];

		SaveArchetype(Ops, ArchetypeId, ArchetypeCache, ArchetypeSnapshot);
	});

	{
		QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Save_CopySharedFragments);
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Save_CopySharedFragments);

		Ops.SaveSharedFragments(OutSnapshot.SharedFragmentsMap);
	}
}

void FRecallEntityTracker::SaveArchetype(const IRecallEntityManagerOps& Ops, FRecallArchetypeId ArchetypeId,
	FRecallArchetypeSaveCache& ArchetypeCache, FRecallArchetypeSnapshot& OutArchetypeSnapshot) const
{
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Save_CopyArchetypes);
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Save_CopyArchetype);

	// Order our archetype entities by AbsoluteIndex
	ArchetypeCache.Entities.Sort([](const FRecallEntitySaveCache& lEntityCache, const FRecallEntitySaveCache& rEntityCache)
		{
			return lEntityCache.AbsoluteIndex < rEntityCache.AbsoluteIndex;
		}
	);

	const int32 ChunkCount = Ops.GetArchetypeChunkCount(ArchetypeId);

	OutArchetypeSnapshot.Composition = SaveCache.ArchetypeCompositions[ArchetypeId].GetValue();
	OutArchetypeSnapshot.ChunkSnapshots.SetNum(ChunkCount);

	struct FRecallMutableEntityCache
	{
		int32 ChunkIndex = INDEX_NONE;
		int32 EntityIndex = INDEX_NONE;
	};
	TArray<FRecallMutableEntityCache> MutableEntities;
	MutableEntities.Reserve(ArchetypeCache.Entities.Num());

	// Read all our archetype's entities but split them back into chunks
	int32 EntityIndex = 0;

	{
		QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Save_CopyChunks);
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Save_CopyChunks);

		for (int32 ChunkIndex = 0; ChunkIndex < ChunkCount; ChunkIndex++)
		{
			FRecallChunkSnapshot& ChunkSnapshot = OutArchetypeSnapshot.ChunkSnapshots[ChunkIndex];
			Ops.GetChunkSharedFragments(ArchetypeId, ChunkIndex, ChunkSnapshot.SharedFragmentValues);

			int32 ChunkEntityCount = 0;
			for (int32 ChunkEntityCounterIdx = EntityIndex; ChunkEntityCounterIdx < ArchetypeCache.Entities.Num(); ChunkEntityCounterIdx++)
			{
				const FRecallEntitySaveCache& EntityCache = ArchetypeCache.Entities[ChunkEntityCounterIdx];
				if (EntityCache.ChunkIndex != ChunkIndex)
				{
					break;
				}
				ChunkEntityCount++;
			}

			ChunkSnapshot.EntitySnapshots.SetNum(ChunkEntityCount);

			for (int32 ChunkEntityIndex = 0; ChunkEntityIndex < ChunkEntityCount; EntityIndex++, ChunkEntityIndex++)
			{
				const FRecallEntitySaveCache& EntityCache = ArchetypeCache.Entities[EntityIndex];
				const FMassEntityHandle& Entity = EntityCache.Entity;

				FRecallEntitySnapshot& EntitySnapshot = ChunkSnapshot.EntitySnapshots[ChunkEntityIndex];
				EntitySnapshot.Entity = Entity;
				EntitySnapshot.AbsoluteIndex = EntityCache.AbsoluteIndex;
				EntitySnapshot.bMutable = !IsStaticEntity(Entity);

				if (EntitySnapshot.bMutable)
				{
					FRecallMutableEntityCache& MutableEntity = MutableEntities.AddDefaulted_GetRef();
					MutableEntity.ChunkIndex = ChunkIndex;
					MutableEntity.EntityIndex = ChunkEntityIndex;
				}
				else
				{
					EntitySnapshot.FragmentInstanceList.Reset();
				}
			}
		}
	}

	TArray<FRecallChunkSnapshot>& ChunkSnapshots = OutArchetypeSnapshot.ChunkSnapshots;

	// Scope around the whole ParallelFor, never per entity.
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Save_GetEntityData);
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Save_GetEntityData);

	ParallelFor(TEXT("URecallEntitySubsystem::Save_GetEntityData ParallelFor"), MutableEntities.Num(), Recall::Entity::EntitiesPerBatch, [&Ops, &MutableEntities, &ChunkSnapshots](int32 Index)
		{
			const FRecallMutableEntityCache& MutableEntity = MutableEntities[Index];

			FRecallEntitySnapshot& EntitySnapshot = ChunkSnapshots[MutableEntity.ChunkIndex].EntitySnapshots[MutableEntity.EntityIndex];
			Ops.GetEntityFragments(EntitySnapshot.Entity, EntitySnapshot.FragmentInstanceList);
		}
	);

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
	checkf(EntityIndex == ArchetypeCache.Entities.Num(),
		TEXT("%hs We should have gone through all our entities"), __FUNCTION__);
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
}

//----------------------------------------------------------------------//
// Restore
//----------------------------------------------------------------------//

void FRecallEntityTracker::RestoreEntities(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot)
{
	TArray<TSharedPtr<FRecallArchetypeRestoreCache>>& ArchetypeRestoreCaches = RestoreCache.ArchetypeRestoreCaches;

	InitArchetypeRestoreCaches(Ops, Snapshot);

	PrepareMutableEntities(Ops, Snapshot);

	FCriticalSection EntityManagerLock;
	{
		QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Restore_PrepareArchetypes);
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_PrepareArchetypes);

		ParallelFor(ArchetypeRestoreCaches.Num(), [this, &Ops, &ArchetypeRestoreCaches, &EntityManagerLock](int32 Index)
		{
			FRecallArchetypeRestoreCache& ArchetypeRestoreCache = *ArchetypeRestoreCaches[Index];
			PrepareArchetypeRestoreCache(EntityManagerLock, Ops, ArchetypeRestoreCache);
		});
	}

	// Reserve entities to be restored
	ReserveRestoreEntities(Ops, Snapshot);

	// Restore entities from our archetype snapshot
	// It can be multithreaded because we already reserved our entities
	{
		QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Restore_Archetypes);
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_Archetypes);

		ParallelFor(Snapshot.ArchetypeSnapshots.Num(), [this, &Ops, &Snapshot, &ArchetypeRestoreCaches](int32 Index)
		{
			const FRecallArchetypeSnapshot& ArchetypeSnapshot = Snapshot.ArchetypeSnapshots[Index];
			FRecallArchetypeRestoreCache& ArchetypeRestoreCache = *ArchetypeRestoreCaches[Index];

			RestoreArchetypeEntities(Ops, ArchetypeSnapshot, ArchetypeRestoreCache);
		});
	}

	ReleaseReservedEntities(Ops);

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_SetSharedFragments);
		Ops.RestoreSharedFragments(Snapshot.SharedFragmentsMap);
	}

	Ops.SetSerialNumberGenerator(Snapshot.SerialNumberGenerator);
}

void FRecallEntityTracker::InitArchetypeRestoreCaches(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_InitArchetypes);

	const TArray<FRecallArchetypeSnapshot>& ArchetypeSnapshots = Snapshot.ArchetypeSnapshots;
	TMap<FRecallArchetypeId, TSharedPtr<FRecallArchetypeRestoreCache>>& ArchetypeRestoreMap = RestoreCache.ArchetypeRestoreMap;
	TArray<TSharedPtr<FRecallArchetypeRestoreCache>>& ArchetypeRestoreCaches = RestoreCache.ArchetypeRestoreCaches;

	ArchetypeRestoreMap.Reserve(ArchetypeSnapshots.Num());
	ArchetypeRestoreCaches.SetNum(ArchetypeSnapshots.Num(), EAllowShrinking::No);

	for (int32 Index = 0; Index < ArchetypeSnapshots.Num(); Index++)
	{
		const FRecallArchetypeSnapshot& ArchetypeSnapshot = ArchetypeSnapshots[Index];

		TSharedPtr<FRecallArchetypeRestoreCache> ArchetypeCache = MakeShared<FRecallArchetypeRestoreCache>();
		ArchetypeCache->ArchetypeSnapshotIndex = Index;
		ArchetypeCache->ArchetypeSnapshot = &ArchetypeSnapshot;
		ArchetypeCache->ArchetypeId = Ops.FindOrAddArchetype(ArchetypeSnapshot.Composition.Get());
		check(ArchetypeCache->ArchetypeId != INDEX_NONE);

		ArchetypeRestoreMap.Add(ArchetypeCache->ArchetypeId, ArchetypeCache);
		ArchetypeRestoreCaches[Index] = ArchetypeCache;
	}
}

void FRecallEntityTracker::PrepareMutableEntities(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot)
{
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Restore_PrepareMutableEntities);
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_PrepareMutableEntities);

	TArray<FRecallEntityLocation>& OldEntities = RestoreCache.EntityLocations;
	const TMap<FRecallArchetypeId, TSharedPtr<FRecallArchetypeRestoreCache>>& ArchetypeRestoreMap = RestoreCache.ArchetypeRestoreMap;

	Ops.GetEntityLocations(OldEntities, /*bWithIndices*/ false);

	// Entities of the same archetype are often contiguous, so remember the last archetype to skip the map lookup.
	FRecallArchetypeId LastArchetypeId = INDEX_NONE;
	FRecallArchetypeRestoreCache* ArchetypeCache = nullptr;

	for (const FRecallEntityLocation& OldEntityLocation : OldEntities)
	{
		const FMassEntityHandle& OldEntity = OldEntityLocation.Entity;

		// Skip static entities
		if (IsStaticEntity(OldEntity))
		{
			continue;
		}
		// Is newer than the last entity at that time
		else if (OldEntity.SerialNumber >= Snapshot.SerialNumberGenerator)
		{
			Ops.DestroyEntity(OldEntity);
		}
		else
		{
			// Look for an existing archetype from the snapshot
			if (LastArchetypeId == INDEX_NONE || OldEntityLocation.ArchetypeId != LastArchetypeId)
			{
				LastArchetypeId = OldEntityLocation.ArchetypeId;
				const TSharedPtr<FRecallArchetypeRestoreCache>* ArchetypeCachePtr = ArchetypeRestoreMap.Find(LastArchetypeId);
				ArchetypeCache = ArchetypeCachePtr != nullptr ? ArchetypeCachePtr->Get() : nullptr;
			}

			// Archetype has changed
			if (ArchetypeCache == nullptr || !ensure(ArchetypeCache->ArchetypeSnapshotIndex != INDEX_NONE))
			{
				Ops.DestroyEntity(OldEntity);
			}
			else
			{
				// Cache the mutable entity that could potentially be re-used.
				// It is using the same archetype as the snapshot, but its internal index must be validated later on.
				FRecallEntityRestoreMutableCache& NewEntityCache = ArchetypeCache->MutableEntities.AddDefaulted_GetRef();
				NewEntityCache.EntityHandle = OldEntity;
				NewEntityCache.ArchetypeId = OldEntityLocation.ArchetypeId;
				NewEntityCache.ArchetypeSnapshot = ArchetypeCache->ArchetypeSnapshot;
			}
		}
	}
}

static void CheckIfEntityStillExists(const IRecallEntityManagerOps& Ops, FRecallEntityRestoreMutableCache& EntityCache)
{
	const FMassEntityHandle& Entity = EntityCache.EntityHandle;

	// Refresh the entity's absolute and chunk index
	Ops.GetEntityIndexInArchetype(Entity, EntityCache.ArchetypeId, EntityCache.AbsoluteIndex, EntityCache.ChunkIndex);

	checkf(EntityCache.ArchetypeSnapshot != nullptr,
		TEXT("%hs Archetype snapshot should exist so the entity can be restored"), __FUNCTION__);

	// Verify that the entity is still at the same location in the archetype.
	if (EntityCache.ArchetypeSnapshot->ChunkSnapshots.IsValidIndex(EntityCache.ChunkIndex))
	{
		const FRecallChunkSnapshot& ChunkSnapshot = EntityCache.ArchetypeSnapshot->ChunkSnapshots[EntityCache.ChunkIndex];
		const TArray<FRecallEntitySnapshot>& EntitySnapshots = ChunkSnapshot.EntitySnapshots;

		// The entities of a chunk are contiguous, so the place in the archetype gives the place in the snapshot
		const int32 SnapshotIndex = EntitySnapshots.Num() > 0 ? EntityCache.AbsoluteIndex - EntitySnapshots[0].AbsoluteIndex : INDEX_NONE;
		EntityCache.bStillExists = EntitySnapshots.IsValidIndex(SnapshotIndex)
			&& EntitySnapshots[SnapshotIndex].AbsoluteIndex == EntityCache.AbsoluteIndex
			&& EntitySnapshots[SnapshotIndex].Entity == Entity;
	}
	else
	{
		EntityCache.bStillExists = false;
	}
}

void FRecallEntityTracker::PrepareArchetypeRestoreCache(FCriticalSection& EntityManagerLock, IRecallEntityManagerOps& Ops,
	FRecallArchetypeRestoreCache& ArchetypeRestoreCache) const
{
	TArray<FRecallEntityRestoreMutableCache>& MutableEntities = ArchetypeRestoreCache.MutableEntities;

	// Update absolute and chunk indices for entities
	for (FRecallEntityRestoreMutableCache& EntityCache : MutableEntities)
	{
		CheckIfEntityStillExists(Ops, EntityCache);
	}

	// Order the entities by absolute index
	// This way, if an entity at the front of the chunk is destroyed, then the next entities won't have the same absolute index anymore
	MutableEntities.Sort(
		[](const FRecallEntityRestoreMutableCache& lEntity, const FRecallEntityRestoreMutableCache& rEntity)
		{
			check(lEntity.ArchetypeId == rEntity.ArchetypeId);
			return lEntity.AbsoluteIndex < rEntity.AbsoluteIndex;
		}
	);

	int32 PreviousChunkIndex = INDEX_NONE;
	bool bDirtyChunk = false;

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
	// Validate previous entities
	int32 ChunkEntityStartIndex = 0;

	int32 RefreshChunkUntilEntityIndex = INDEX_NONE;
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG

	// Destroy entities that have changed since the snapshot
	for (int32 EntityIndex = 0; EntityIndex < MutableEntities.Num(); EntityIndex++)
	{
		FRecallEntityRestoreMutableCache& EntityCache = MutableEntities[EntityIndex];
		const FMassEntityHandle& OldEntity = EntityCache.EntityHandle;

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
		// While validating entities inside a dirty chunk, skip destroyed entities
		if (RefreshChunkUntilEntityIndex != INDEX_NONE)
		{
			if (!Ops.IsEntityValid(OldEntity))
			{
				if (EntityIndex == RefreshChunkUntilEntityIndex)
				{
					RefreshChunkUntilEntityIndex = INDEX_NONE;
				}
				continue;
			}
		}

		checkf(Ops.IsEntityValid(OldEntity),
			TEXT("%hs Entity must valid"), __FUNCTION__);

		int32 OldAbsoluteIndex = EntityCache.AbsoluteIndex;
		int32 OldChunkIndex = EntityCache.ChunkIndex;
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG

		checkf(EntityCache.ChunkIndex >= PreviousChunkIndex,
			TEXT("%hs Should never go back to previous chunks"), __FUNCTION__);

		// Keep track of the current chunk.
		if (PreviousChunkIndex != EntityCache.ChunkIndex)
		{
#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
			checkf(RefreshChunkUntilEntityIndex == INDEX_NONE,
				TEXT("%hs Should not change chunk while validating dirty chunk"), __FUNCTION__);

			ChunkEntityStartIndex = EntityIndex;
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG

			PreviousChunkIndex = EntityCache.ChunkIndex;
			bDirtyChunk = false;
		}

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
		// Re-validate entities inside a dirty chunk
		if (RefreshChunkUntilEntityIndex != INDEX_NONE)
		{
			CheckIfEntityStillExists(Ops, EntityCache);

			ensureAlwaysMsgf(OldAbsoluteIndex == EntityCache.AbsoluteIndex && OldChunkIndex == EntityCache.ChunkIndex,
				TEXT("%hs Previous entities should not move when an entity is destroyed"), __FUNCTION__);
		}
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
		if ((!bDirtyChunk || RefreshChunkUntilEntityIndex != INDEX_NONE) && EntityCache.bStillExists)
#else // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
		if (!bDirtyChunk && EntityCache.bStillExists)
#endif
		{
			check(EntityCache.ChunkIndex == PreviousChunkIndex);
#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
			ArchetypeRestoreCache.ExistingEntityAbsoluteIndices.Add(EntityCache.AbsoluteIndex);
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
		}
		else
		{
			{
				FScopeLock ScopeLock(&EntityManagerLock);
				Ops.DestroyEntity(OldEntity);
			}

			bDirtyChunk = true;

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
			checkf(RefreshChunkUntilEntityIndex == INDEX_NONE,
				TEXT("%hs RefreshChunkUntilEntityIndex was not reset"), __FUNCTION__);

			RefreshChunkUntilEntityIndex = EntityIndex;
			EntityIndex = ChunkEntityStartIndex - 1;
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
		}
	}
}

void FRecallEntityTracker::ReserveRestoreEntities(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot)
{
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Restore_ReserveEntities);
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_ReserveEntities);

	TArray<FMassEntityHandle>& ReservedEntities = RestoreCache.ReservedEntities;
	ReservedEntities.SetNum(Snapshot.LastEntityIndex + 1, EAllowShrinking::No);

	// The entities kept are not free, so only the ones to recreate and the unused ones are reserved
	int32 LastEntityIndex = INDEX_NONE;
	while (LastEntityIndex < Snapshot.LastEntityIndex)
	{
		const FMassEntityHandle NewEntity = Ops.ReserveEntity();

		checkf(NewEntity.Index > LastEntityIndex,
			TEXT("%hs Entities should be ordered"), __FUNCTION__);

		LastEntityIndex = NewEntity.Index;
		if (!ReservedEntities.IsValidIndex(LastEntityIndex))
		{
			ReservedEntities.SetNum(LastEntityIndex + 1, EAllowShrinking::No);
		}
		ReservedEntities[LastEntityIndex] = NewEntity;
	}
}

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
static void ValidateRestoredEntity(const IRecallEntityManagerOps& Ops,
	FRecallArchetypeId ArchetypeId, const TSet<int32>& ExistingEntityAbsoluteIndices,
	const FRecallEntitySnapshot& EntitySnapshot, int32 ChunkIndex, const FMassEntityHandle& Entity, bool bIsExisting)
{
	checkf(Ops.FindEntityArchetype(Entity) == ArchetypeId,
		TEXT("%hs Archetype should match"), __FUNCTION__);

	int32 NewAbsoluteIndex = INDEX_NONE, NewChunkIndex = INDEX_NONE;
	Ops.GetEntityIndexInArchetype(Entity, ArchetypeId, NewAbsoluteIndex, NewChunkIndex);

	ensureAlwaysMsgf(NewAbsoluteIndex == EntitySnapshot.AbsoluteIndex && ChunkIndex == NewChunkIndex,
		TEXT("%hs Entities should keep the same internal order"), __FUNCTION__);
	ensureAlwaysMsgf(Entity == EntitySnapshot.Entity,
		TEXT("%hs Entities should be persistent between rollback"), __FUNCTION__);

	if (bIsExisting)
	{
		checkf(ExistingEntityAbsoluteIndices.Contains(NewAbsoluteIndex),
			TEXT("%hs Entity should already exist"), __FUNCTION__);
	}
}
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG

void FRecallEntityTracker::RestoreArchetypeEntities(IRecallEntityManagerOps& Ops, const FRecallArchetypeSnapshot& ArchetypeSnapshot,
	FRecallArchetypeRestoreCache& ArchetypeRestoreCache)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_Archetype);

	const FRecallArchetypeId ArchetypeId = ArchetypeRestoreCache.ArchetypeId;
	TArray<FMassEntityHandle>& EntitiesToBuild = ArchetypeRestoreCache.EntitiesToBuild;
	TArray<const FRecallEntitySnapshot*>& EntitiesToRestore = ArchetypeRestoreCache.EntitiesToRestore;
	TArray<FMassEntityHandle>& ReservedEntities = RestoreCache.ReservedEntities;

	for (int32 ChunkIndex = 0; ChunkIndex < ArchetypeSnapshot.ChunkSnapshots.Num(); ChunkIndex++)
	{
		const FRecallChunkSnapshot& ChunkSnapshot = ArchetypeSnapshot.ChunkSnapshots[ChunkIndex];

		// Empty chunks still need their shared fragment values restored, so that future entities placed into this
		// archetype pick the same chunk on every client (chunk selection matches on shared fragment values, even
		// for empty chunks that retain the values from whichever entity last occupied them).
		if (ChunkSnapshot.EntitySnapshots.Num() == 0)
		{
			Ops.EnsureChunkSharedFragments(ArchetypeId, ChunkIndex, ChunkSnapshot.SharedFragmentValues);
			continue;
		}

		// Recreate the entities that were destroyed, in snapshot order: the entities kept are already at the front of
		// the chunk, so building the others at its end puts every entity back at its snapshot place.
		// We skip all the static entities. This is a bit risky, but this is a major optimization.
		EntitiesToBuild.Reset();
		for (const FRecallEntitySnapshot& EntitySnapshot : ChunkSnapshot.EntitySnapshots)
		{
			if (!EntitySnapshot.bMutable)
			{
				continue;
			}

			const FMassEntityHandle& OldEntity = EntitySnapshot.Entity;
			FMassEntityHandle& ReservedEntity = ReservedEntities[OldEntity.Index];
			if (ReservedEntity.IsSet())
			{
				Ops.RestoreEntitySerialNumber(ReservedEntity, OldEntity.SerialNumber);
				EntitiesToBuild.Add(ReservedEntity);
				ReservedEntity.Reset();
			}

			EntitiesToRestore.Add(&EntitySnapshot);
		}

		Ops.BuildEntities(ArchetypeId, ChunkIndex, ChunkSnapshot.SharedFragmentValues, EntitiesToBuild);

#if WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
		for (const FRecallEntitySnapshot& EntitySnapshot : ChunkSnapshot.EntitySnapshots)
		{
			if (EntitySnapshot.bMutable)
			{
				const bool bIsExisting = ArchetypeRestoreCache.ExistingEntityAbsoluteIndices.Contains(EntitySnapshot.AbsoluteIndex);
				ValidateRestoredEntity(Ops, ArchetypeId, ArchetypeRestoreCache.ExistingEntityAbsoluteIndices,
					EntitySnapshot, ChunkIndex, EntitySnapshot.Entity, bIsExisting);
			}
		}
#endif // WITH_RECALL_ENTITY_SNAPSHOT_DEBUG
	}

	// Every entity is at its place, they can be written in parallel
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_SetEntityData);

	ParallelFor(TEXT("URecallEntitySubsystem::Restore_SetEntityData ParallelFor"), EntitiesToRestore.Num(), Recall::Entity::EntitiesPerBatch,
		[&Ops, &EntitiesToRestore](int32 Index)
		{
			const FRecallEntitySnapshot& EntitySnapshot = *EntitiesToRestore[Index];
			Ops.SetEntityFragments(EntitySnapshot.Entity, EntitySnapshot.FragmentInstanceList);
		}
	);
}

void FRecallEntityTracker::ReleaseReservedEntities(IRecallEntityManagerOps& Ops)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(URecallEntitySubsystem::Restore_ReleaseReservedEntities);

	// Entity indices that are not used in the snapshot. The free indices are ordered from the last one to the first one,
	// so releasing in the same order never has to move them.
	TArray<FMassEntityHandle>& ReservedEntities = RestoreCache.ReservedEntities;
	for (int32 EntityIndex = ReservedEntities.Num() - 1; EntityIndex >= 0; EntityIndex--)
	{
		const FMassEntityHandle& ReservedEntity = ReservedEntities[EntityIndex];
		if (ReservedEntity.IsSet())
		{
			Ops.ReleaseReservedEntity(ReservedEntity);
		}
	}
}

//----------------------------------------------------------------------//
// Static entities
//----------------------------------------------------------------------//

void FRecallEntityTracker::BeginStaticEntities(const IRecallEntityManagerOps& Ops)
{
	// Entities created beforehand are considered as static by default
	LastStaticEntitySerialNumber = Ops.GetSerialNumberGenerator() - 1;
	checkf(LastStaticEntitySerialNumber == 0,
		TEXT("%hs Static entities should be created first."), __FUNCTION__);
}

//----------------------------------------------------------------------//
// Registry
//----------------------------------------------------------------------//

void FRecallEntityTracker::AddBuiltEntityConfig(const FSoftObjectPath& EntityConfig)
{
	Registry.BuiltEntityConfigs.AddUnique(EntityConfig);
}

const FRecallControllerEntityEntry* FRecallEntityTracker::FindControllerEntry(const FString& ControllerID) const
{
	return Registry.ControllerEntries.FindByPredicate([&ControllerID](const FRecallControllerEntityEntry& ControllerEntry)
		{
			return ControllerEntry.ControllerID == ControllerID;
		});
}

void FRecallEntityTracker::RegisterControllerEntity(const FString& ControllerID, const FMassEntityHandle& Entity,
	const TObjectPtr<const UMassEntityConfigAsset>& EntityConfigAsset)
{
	if (ensureAlwaysMsgf(!ControllerID.IsEmpty(), TEXT("ControllerID should be valid")) &&
		ensureAlwaysMsgf(!HasControllerOwnedEntity(ControllerID),
			TEXT("%hs We already have an entity registered for Controller: %s"), __FUNCTION__, *ControllerID))
	{
		Registry.ControllerEntries.Add(FRecallControllerEntityEntry{ ControllerID, Entity, EntityConfigAsset });
	}
}

void FRecallEntityTracker::UnregisterControllerEntity(const FString& ControllerID)
{
	Registry.ControllerEntries.RemoveAll([&ControllerID](const FRecallControllerEntityEntry& ControllerEntry)
		{
			return ControllerEntry.ControllerID == ControllerID;
		});
}

bool FRecallEntityTracker::HasControllerOwnedEntity(const FString& ControllerID) const
{
	return FindControllerEntry(ControllerID) != nullptr;
}

bool FRecallEntityTracker::FindOwnerControllerId(const FMassEntityHandle& Entity, FString& OutControllerID) const
{
	const FRecallControllerEntityEntry* ControllerEntryPtr = Registry.ControllerEntries.FindByPredicate([&Entity](const FRecallControllerEntityEntry& ControllerEntry)
		{
			return ControllerEntry.EntityHandle == Entity;
		});

	if (ControllerEntryPtr != nullptr)
	{
		OutControllerID = ControllerEntryPtr->ControllerID;
		return true;
	}

	return false;
}

bool FRecallEntityTracker::FindControllerOwnedEntity(const FString& ControllerID, FMassEntityHandle& OutEntity) const
{
	if (const FRecallControllerEntityEntry* ControllerEntryPtr = FindControllerEntry(ControllerID))
	{
		OutEntity = ControllerEntryPtr->EntityHandle;
		return true;
	}

	return false;
}

TArray<FString> FRecallEntityTracker::GetControllerIDs() const
{
	TArray<FString> ControllerIDs;
	ControllerIDs.Reserve(Registry.ControllerEntries.Num());

	Algo::Transform(Registry.ControllerEntries, ControllerIDs,
		[](const FRecallControllerEntityEntry& Entry) { return Entry.ControllerID; });

	ControllerIDs.Sort();

	return ControllerIDs;
}

TArray<FMassEntityHandle> FRecallEntityTracker::GetControllerEntities() const
{
	const TArray<FString> ControllerIDs = GetControllerIDs();

	TArray<FMassEntityHandle> ControllerEntities;
	ControllerEntities.Reserve(ControllerIDs.Num());

	Algo::Transform(ControllerIDs, ControllerEntities,
		[this](const FString& ControllerID)
	{
		FMassEntityHandle ControllerEntity;
		FindControllerOwnedEntity(ControllerID, ControllerEntity);
		return ControllerEntity;
	});

	return ControllerEntities;
}

FRecallControllerEntityData FRecallEntityTracker::GetControllerEntityData(const IRecallEntityManagerOps& Ops, const FString& ControllerID) const
{
	const FRecallControllerEntityEntry* ControllerEntryPtr = FindControllerEntry(ControllerID);
	checkf(ControllerEntryPtr != nullptr, TEXT("Controller should exist"));

	FRecallControllerEntityData EntityData;
	EntityData.EntityConfig = ControllerEntryPtr->EntityConfig;
	Ops.GetEntityFragments(ControllerEntryPtr->EntityHandle, EntityData.FragmentInstanceList);

	return EntityData;
}
