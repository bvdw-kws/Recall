// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "MassArchetypeTypes.h"
#include "Mass/EntityHandle.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/StructView.h"

struct FRecallSharedFragmentValuesSnapshot;

/**
 * Identifies an archetype inside one IRecallEntityManagerOps backend. Assigned by the backend, runtime only: snapshots
 * store archetype compositions, never IDs, so the IDs of two backends (or two runs) never need to match.
 */
using FRecallArchetypeId = int32;

/** Where an entity lives: its archetype, and its place in the archetype's chunks. */
struct FRecallEntityLocation
{
	FMassEntityHandle Entity;
	FRecallArchetypeId ArchetypeId = INDEX_NONE;
	int32 AbsoluteIndex = INDEX_NONE;
	int32 ChunkIndex = INDEX_NONE;
};

/**
 * The entity storage FRecallEntityTracker drives: Mass-level operations with no bookkeeping of their own.
 * FRecallMassEntityManagerOps is the production implementation (on top of FMassEntityManager), automation tests also
 * use a fake (FRecallTestEntityManager) to simulate entities without Mass. All the logic around these operations lives
 * in FRecallEntityTracker, so every backend runs the same production code.
 *
 * Shared fragments are identified by their hash in the entity manager, like in the snapshot.
 *
 * Threading: the tracker calls these from its ParallelFors, exactly like it used to call FMassEntityManager:
 * - GetEntityFragments, GetEntityIndexInArchetype, FindEntityArchetype, IsEntityValid and GetChunkSharedFragments
 *   run concurrently with each other;
 * - BuildEntities, EnsureChunkSharedFragments, RestoreEntitySerialNumber and SetEntityFragments run concurrently on
 *   different archetypes, with already reserved entities;
 * - DestroyEntity runs under a lock held by the tracker, concurrently with reads of other archetypes.
 * Everything else (in particular whatever can add an archetype or an entity slot) is only called serially.
 */
class IRecallEntityManagerOps
{
public:
	virtual ~IRecallEntityManagerOps() = default;

	//----------------------------------------------------------------------//
	// Archetypes
	//----------------------------------------------------------------------//

	/** The archetype with exactly this composition, created if needed. */
	virtual FRecallArchetypeId FindOrAddArchetype(const FMassArchetypeCompositionDescriptor& Composition) = 0;
	virtual FMassArchetypeCompositionDescriptor GetArchetypeComposition(FRecallArchetypeId ArchetypeId) const = 0;
	/** Number of chunks, empty chunks included. */
	virtual int32 GetArchetypeChunkCount(FRecallArchetypeId ArchetypeId) const = 0;
	virtual void GetChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, FRecallSharedFragmentValuesSnapshot& OutValues) const = 0;
	/**
	 * Make the chunk exist and, if it is empty, hold these shared fragment values, so the next entity placed in the
	 * archetype picks the same chunk on every client.
	 */
	virtual void EnsureChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values) = 0;

	//----------------------------------------------------------------------//
	// Entities
	//----------------------------------------------------------------------//

	/**
	 * Every built entity, in entity index order (reserved entities are left out, as FMassEntityManager::GetAllEntities
	 * does). AbsoluteIndex/ChunkIndex are only filled with bWithIndices (computing them has a cost the restore does not
	 * need upfront).
	 */
	virtual void GetEntityLocations(TArray<FRecallEntityLocation>& OutLocations, bool bWithIndices) = 0;
	/** Archetype of a built entity, INDEX_NONE otherwise. Never adds an archetype. */
	virtual FRecallArchetypeId FindEntityArchetype(const FMassEntityHandle& Entity) const = 0;
	/** Place of a built entity in ArchetypeId, which must be its archetype. */
	virtual void GetEntityIndexInArchetype(const FMassEntityHandle& Entity, FRecallArchetypeId ArchetypeId, int32& OutAbsoluteIndex, int32& OutChunkIndex) const = 0;
	virtual bool IsEntityValid(const FMassEntityHandle& Entity) const = 0;

	virtual FMassEntityHandle ReserveEntity() = 0;
	virtual void ReleaseReservedEntity(const FMassEntityHandle& Entity) = 0;
	/** Give a reserved (not built) entity a serial number of a previous frame. */
	virtual void RestoreEntitySerialNumber(FMassEntityHandle& Entity, int32 SerialNumber) = 0;
	/** Build reserved entities, in order, at the end of ChunkIndex (created with Values if needed). */
	virtual void BuildEntities(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values,
		TConstArrayView<FMassEntityHandle> Entities) = 0;
	/** Batch create Count entities with the given fragment values, appended to OutEntities. */
	virtual void CreateEntities(FRecallArchetypeId ArchetypeId, const FRecallSharedFragmentValuesSnapshot& Values,
		TConstArrayView<FInstancedStruct> FragmentValues, int32 Count, TArray<FMassEntityHandle>& OutEntities) = 0;
	/** Destroy a built or reserved entity, without signaling observers. */
	virtual void DestroyEntity(const FMassEntityHandle& Entity) = 0;
	virtual void DestroyAllEntities() = 0;

	//----------------------------------------------------------------------//
	// Fragment data
	//----------------------------------------------------------------------//

	virtual void GetEntityFragments(const FMassEntityHandle& Entity, TArray<FInstancedStruct>& OutFragments) const = 0;
	virtual void SetEntityFragments(const FMassEntityHandle& Entity, TConstArrayView<FInstancedStruct> Fragments) = 0;

	//----------------------------------------------------------------------//
	// Shared fragments
	//----------------------------------------------------------------------//

	/** Register a shared fragment value (its first value becomes its reset value), returns its hash. */
	virtual uint32 AddSharedFragment(FConstStructView Fragment) = 0;
	/** Register a const shared fragment value, returns its hash. */
	virtual uint32 AddConstSharedFragment(FConstStructView Fragment) = 0;
	/** Copy the value of every (non const) shared fragment, by hash. */
	virtual void SaveSharedFragments(TMap<uint32, FInstancedStruct>& OutFragments) const = 0;
	/** Copy back saved values. Shared fragments missing from Fragments get their reset value. */
	virtual void RestoreSharedFragments(const TMap<uint32, FInstancedStruct>& Fragments) = 0;
	/** Give every shared fragment its reset value. */
	virtual void ResetSharedFragments() = 0;

	//----------------------------------------------------------------------//
	// Serial numbers
	//----------------------------------------------------------------------//

	/** The serial number the next reserved entity gets. */
	virtual int32 GetSerialNumberGenerator() const = 0;
	virtual void SetSerialNumberGenerator(int32 SerialNumber) = 0;
};
