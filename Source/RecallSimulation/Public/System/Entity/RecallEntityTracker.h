// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "Mass/EntityHandle.h"
#include "System/Entity/RecallEntityTypes.h"
#include "System/Entity/Snapshot/RecallEntitySnapshotCacheTypes.h"

class IRecallEntityManagerOps;
class UMassEntityConfigAsset;

struct FRecallEntityManagerSnapshot;

/**
 * Owns the entity bookkeeping of the entity subsystem (registry of controller entities and built configs, static
 * entities) and all the logic on top of the entity manager: the snapshot save/restore and the reset.
 * It is a plain C++ class (no UObject, no UWorld) that only talks to the entities through IRecallEntityManagerOps, so
 * automation tests run the production logic on a standalone Mass entity manager or on fake entities.
 * URecallEntitySubsystem adds everything that needs the world (entity components, templates, assets).
 */
class RECALLSIMULATION_API FRecallEntityTracker
{
public:
	FRecallEntityTracker() = default;
	FRecallEntityTracker(const FRecallEntityTracker&) = delete;
	FRecallEntityTracker& operator=(const FRecallEntityTracker&) = delete;

	//----------------------------------------------------------------------//
	// Snapshot
	//----------------------------------------------------------------------//

	/** Save every entity (static ones without their fragments), the shared fragments and the registry. */
	void Save(IRecallEntityManagerOps& Ops, FRecallEntityManagerSnapshot& OutSnapshot);

	/**
	 * Restore the mutable entities of a snapshot, keeping the archetype, chunk and order of every entity so the
	 * simulation stays deterministic. Entities that did not change are kept as they are (only their fragments are
	 * restored), static entities are never touched.
	 */
	void Restore(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot);

	/** Destroy every entity and forget everything, back to before the static entities were created. */
	void Reset(IRecallEntityManagerOps& Ops);

	//----------------------------------------------------------------------//
	// Static entities
	//----------------------------------------------------------------------//

	/**
	 * Entities created until the end of the static entities are static: never saved with their fragments nor restored.
	 * BeginStaticEntities must be called before any entity is created.
	 */
	void BeginStaticEntities(const IRecallEntityManagerOps& Ops);
	/** Count one more static entity. Returns the serial number it must have. */
	int32 AddStaticEntity() { return ++LastStaticEntitySerialNumber; }

	FORCEINLINE bool IsStaticEntity(const FMassEntityHandle& Entity) const { return Entity.SerialNumber <= LastStaticEntitySerialNumber; }
	FORCEINLINE int32 GetLastStaticEntitySerialNumber() const { return LastStaticEntitySerialNumber; }

	//----------------------------------------------------------------------//
	// Registry
	//----------------------------------------------------------------------//

	/** Remember a config entities were built from, so its archetypes can be recreated before a restore. */
	void AddBuiltEntityConfig(const FSoftObjectPath& EntityConfig);

	void RegisterControllerEntity(const FString& ControllerID, const FMassEntityHandle& Entity, const TObjectPtr<const UMassEntityConfigAsset>& EntityConfigAsset);
	void UnregisterControllerEntity(const FString& ControllerID);

	bool HasControllerOwnedEntity(const FString& ControllerID) const;
	bool FindOwnerControllerId(const FMassEntityHandle& Entity, FString& OutControllerID) const;
	bool FindControllerOwnedEntity(const FString& ControllerID, FMassEntityHandle& OutEntity) const;

	/** Sorted. */
	TArray<FString> GetControllerIDs() const;
	/** In the order of GetControllerIDs. */
	TArray<FMassEntityHandle> GetControllerEntities() const;
	int32 GetControllerCount() const { return Registry.ControllerEntries.Num(); }

	/** Config and fragments of the entity of a registered controller. */
	FRecallControllerEntityData GetControllerEntityData(const IRecallEntityManagerOps& Ops, const FString& ControllerID) const;

	const FRecallEntityRegistry& GetRegistry() const { return Registry; }
	/** For the garbage collector only (the registry references entity config assets). */
	FRecallEntityRegistry& GetMutableRegistryForGC() { return Registry; }

private:
	void SaveEntities(IRecallEntityManagerOps& Ops, FRecallEntityManagerSnapshot& OutSnapshot);
	void SaveArchetype(const IRecallEntityManagerOps& Ops, FRecallArchetypeId ArchetypeId, FRecallArchetypeSaveCache& ArchetypeCache,
		FRecallArchetypeSnapshot& OutArchetypeSnapshot) const;

	void RestoreEntities(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot);
	/** Find or create the archetype of every archetype snapshot. */
	void InitArchetypeRestoreCaches(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot);
	/** Destroy the mutable entities that cannot be kept, gather the others in the cache of their archetype. */
	void PrepareMutableEntities(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot);
	/** Keep the entities still at their snapshot place, destroy the others. */
	void PrepareArchetypeRestoreCache(FCriticalSection& EntityManagerLock, IRecallEntityManagerOps& Ops,
		FRecallArchetypeRestoreCache& ArchetypeRestoreCache) const;
	/** Reserve every entity index up to the snapshot's last one, hand out the ones to recreate to their archetype. */
	void ReserveRestoreEntities(IRecallEntityManagerOps& Ops, const FRecallEntityManagerSnapshot& Snapshot);
	void RestoreArchetypeEntities(IRecallEntityManagerOps& Ops, const FRecallArchetypeSnapshot& ArchetypeSnapshot,
		FRecallArchetypeRestoreCache& ArchetypeRestoreCache) const;
	void ReleaseReservedEntities(IRecallEntityManagerOps& Ops);

	const FRecallControllerEntityEntry* FindControllerEntry(const FString& ControllerID) const;

	FRecallEntityRegistry Registry;
	int32 LastStaticEntitySerialNumber = 0;

	// Reused between frames to avoid allocations
	FRecallEntitySaveCacheManager SaveCache;
	FRecallEntityRestoreCacheManager RestoreCache;
};
