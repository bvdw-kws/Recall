// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "Mass/EntityHandle.h"
#include "System/Entity/RecallEntityManagerOps.h"
#include "System/Entity/Snapshot/RecallEntitySnapshotTypes.h"

// Define RECALL_ENTITY_SNAPSHOT_DEBUG_ENABLED (see RecallSimulation.Build.cs) to check that saving and restoring a
// snapshot keeps the archetype and chunk order of the entities.
#ifndef RECALL_ENTITY_SNAPSHOT_DEBUG_ENABLED
	#define RECALL_ENTITY_SNAPSHOT_DEBUG_ENABLED 0
#endif // #ifndef RECALL_ENTITY_SNAPSHOT_DEBUG_ENABLED

#define WITH_RECALL_ENTITY_SNAPSHOT_DEBUG ((UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT) && RECALL_ENTITY_SNAPSHOT_DEBUG_ENABLED)

struct FRecallEntitySaveCache
{
	FMassEntityHandle Entity;
	int32 AbsoluteIndex{ INDEX_NONE };
	int32 ChunkIndex{ INDEX_NONE };
};

struct FRecallArchetypeSaveCache
{
	TArray<FRecallEntitySaveCache> Entities;

	void ResetCache()
	{
		Entities.Reset();
	}
};

struct FRecallEntitySaveCacheManager
{
	TArray<FRecallEntityLocation> EntityLocations;
	TMap<FRecallArchetypeId, FRecallArchetypeSaveCache> ArchetypeCacheMap;
	/** Archetypes in the order of the snapshot: first encountered by entity index. */
	TArray<FRecallArchetypeId> ArchetypeIds;

	void ResetCache()
	{
		EntityLocations.Reset();
		ArchetypeIds.Reset();

		for (auto& ArchetypeCache : ArchetypeCacheMap)
		{
			ArchetypeCache.Value.ResetCache();
		}
	}
};

/*
* Cache of a mutable entity to evaluate if we should destroy or restore it
*/
struct FRecallEntityRestoreMutableCache
{
	FMassEntityHandle EntityHandle;
	FRecallArchetypeId ArchetypeId = INDEX_NONE;
	const FRecallArchetypeSnapshot* ArchetypeSnapshot = nullptr;
	int32 AbsoluteIndex = INDEX_NONE;
	int32 ChunkIndex = INDEX_NONE;
	bool bStillExists = true;
};

/**
* Cache used in thread to restore our archetype
*/
struct FRecallArchetypeRestoreCache
{
	FRecallArchetypeId ArchetypeId = INDEX_NONE;
	const FRecallArchetypeSnapshot* ArchetypeSnapshot = nullptr;
	int32 ArchetypeSnapshotIndex = INDEX_NONE;
	TArray<FRecallEntityRestoreMutableCache> MutableEntities;
	TSet<int32> ExistingEntityAbsoluteIndices;
	TMap<int32, FMassEntityHandle> ReservedEntities;
	/** Per chunk scratch: the reserved entities to build, in snapshot order. */
	TArray<FMassEntityHandle> EntitiesToBuild;
};

struct FRecallEntityRestoreCacheManager
{
	TArray<FRecallEntityLocation> EntityLocations;
	TMap<FRecallArchetypeId, TSharedPtr<FRecallArchetypeRestoreCache>> ArchetypeRestoreMap;
	TArray<TSharedPtr<FRecallArchetypeRestoreCache>> ArchetypeRestoreCaches;
	TMap<int32, FMassEntityHandle> ReservedEntities;

	void ResetCache()
	{
		EntityLocations.Reset();
		ArchetypeRestoreMap.Reset();
		ArchetypeRestoreCaches.Reset();
		ReservedEntities.Reset();
	}
};
