// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "System/Entity/RecallEntityManagerOps.h"

struct FMassArchetypeCreationParams;
struct FMassArchetypeSharedFragmentValues;
struct FMassEntityManager;
struct FMassEntityTemplate;

/**
 * Production IRecallEntityManagerOps: forwards to an FMassEntityManager (the world's one, or a standalone one in
 * automation tests). It only maps archetype handles to FRecallArchetypeId and shared fragment values to their hashes.
 */
class RECALLSIMULATION_API FRecallMassEntityManagerOps final : public IRecallEntityManagerOps
{
public:
	explicit FRecallMassEntityManagerOps(FMassEntityManager& InEntityManager);

	FMassEntityManager& GetEntityManager() const { return *EntityManager; }

	/** ID of an existing archetype (e.g. an entity template's one), registered if needed. */
	FRecallArchetypeId FindOrAddArchetypeHandle(const FMassArchetypeHandle& ArchetypeHandle);
	/** Like FindOrAddArchetype, with creation params for a new archetype (e.g. a small chunk size in tests). */
	FRecallArchetypeId FindOrAddArchetypeWithParams(const FMassArchetypeCompositionDescriptor& Composition, const FMassArchetypeCreationParams& CreationParams);
	const FMassArchetypeHandle& GetArchetypeHandle(FRecallArchetypeId ArchetypeId) const;

	/** Batch create Count entities from an entity template, appended to OutEntities. */
	void CreateEntities(const FMassEntityTemplate& EntityTemplate, int32 Count, TArray<FMassEntityHandle>& OutEntities);

	FMassArchetypeSharedFragmentValues ResolveSharedFragments(const FRecallSharedFragmentValuesSnapshot& Values) const;
	void SnapshotSharedFragments(const FMassArchetypeSharedFragmentValues& SharedFragmentValues, FRecallSharedFragmentValuesSnapshot& OutValues) const;

	// IRecallEntityManagerOps implementation Begin
	virtual FRecallArchetypeId FindOrAddArchetype(const FMassArchetypeCompositionDescriptor& Composition) override;
	virtual FMassArchetypeCompositionDescriptor GetArchetypeComposition(FRecallArchetypeId ArchetypeId) const override;
	virtual int32 GetArchetypeChunkCount(FRecallArchetypeId ArchetypeId) const override;
	virtual void GetChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, FRecallSharedFragmentValuesSnapshot& OutValues) const override;
	virtual void EnsureChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values) override;
	virtual void GetEntityLocations(TArray<FRecallEntityLocation>& OutLocations, bool bWithIndices) override;
	virtual FRecallArchetypeId FindEntityArchetype(const FMassEntityHandle& Entity) const override;
	virtual void GetEntityIndexInArchetype(const FMassEntityHandle& Entity, FRecallArchetypeId ArchetypeId, int32& OutAbsoluteIndex, int32& OutChunkIndex) const override;
	virtual bool IsEntityValid(const FMassEntityHandle& Entity) const override;
	virtual FMassEntityHandle ReserveEntity() override;
	virtual void ReleaseReservedEntity(const FMassEntityHandle& Entity) override;
	virtual void RestoreEntitySerialNumber(FMassEntityHandle& Entity, int32 SerialNumber) override;
	virtual void BuildEntities(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values,
		TConstArrayView<FMassEntityHandle> Entities) override;
	virtual void CreateEntities(FRecallArchetypeId ArchetypeId, const FRecallSharedFragmentValuesSnapshot& Values,
		TConstArrayView<FInstancedStruct> FragmentValues, int32 Count, TArray<FMassEntityHandle>& OutEntities) override;
	virtual void DestroyEntity(const FMassEntityHandle& Entity) override;
	virtual void DestroyAllEntities() override;
	virtual void GetEntityFragments(const FMassEntityHandle& Entity, TArray<FInstancedStruct>& OutFragments) const override;
	virtual void SetEntityFragments(const FMassEntityHandle& Entity, TConstArrayView<FInstancedStruct> Fragments) override;
	virtual uint32 AddSharedFragment(FConstStructView Fragment) override;
	virtual uint32 AddConstSharedFragment(FConstStructView Fragment) override;
	virtual void SaveSharedFragments(TMap<uint32, FInstancedStruct>& OutFragments) const override;
	virtual void RestoreSharedFragments(const TMap<uint32, FInstancedStruct>& Fragments) override;
	virtual void ResetSharedFragments() override;
	virtual int32 GetSerialNumberGenerator() const override;
	virtual void SetSerialNumberGenerator(int32 SerialNumber) override;
	// IRecallEntityManagerOps implementation End

private:
	void CreateEntities_Internal(const FMassArchetypeHandle& ArchetypeHandle, const FMassArchetypeSharedFragmentValues& SharedFragmentValues,
		TConstArrayView<FInstancedStruct> FragmentValues, int32 Count, TArray<FMassEntityHandle>& OutEntities);

	/** Kept alive as long as the IDs below may be used. */
	TSharedRef<FMassEntityManager> EntityManager;

	/** FRecallArchetypeId is the index in Archetypes. Archetypes are only added serially, see IRecallEntityManagerOps. */
	TArray<FMassArchetypeHandle> Archetypes;
	TMap<FMassArchetypeHandle, FRecallArchetypeId> ArchetypeIds;
};
