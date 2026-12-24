// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "System/Entity/RecallMassEntityManagerOps.h"

#include "MassEntityManager.h"
#include "MassEntityTemplate.h"
#include "System/Entity/Snapshot/RecallEntitySnapshotTypes.h"

FRecallMassEntityManagerOps::FRecallMassEntityManagerOps(FMassEntityManager& InEntityManager)
	: EntityManager(InEntityManager.AsShared())
{
}

FRecallArchetypeId FRecallMassEntityManagerOps::FindOrAddArchetypeHandle(const FMassArchetypeHandle& ArchetypeHandle)
{
	check(ArchetypeHandle.IsValid());

	if (const FRecallArchetypeId* ArchetypeId = ArchetypeIds.Find(ArchetypeHandle))
	{
		return *ArchetypeId;
	}

	const FRecallArchetypeId NewArchetypeId = Archetypes.Add(ArchetypeHandle);
	ArchetypeIds.Add(ArchetypeHandle, NewArchetypeId);
	return NewArchetypeId;
}

FRecallArchetypeId FRecallMassEntityManagerOps::FindOrAddArchetypeWithParams(const FMassArchetypeCompositionDescriptor& Composition,
	const FMassArchetypeCreationParams& CreationParams)
{
	return FindOrAddArchetypeHandle(EntityManager->CreateArchetype(Composition, CreationParams));
}

const FMassArchetypeHandle& FRecallMassEntityManagerOps::GetArchetypeHandle(FRecallArchetypeId ArchetypeId) const
{
	checkf(Archetypes.IsValidIndex(ArchetypeId), TEXT("%hs Unknown archetype %d"), __FUNCTION__, ArchetypeId);
	return Archetypes[ArchetypeId];
}

void FRecallMassEntityManagerOps::CreateEntities(const FMassEntityTemplate& EntityTemplate, int32 Count, TArray<FMassEntityHandle>& OutEntities)
{
	CreateEntities_Internal(EntityTemplate.GetArchetype(), EntityTemplate.GetSharedFragmentValues(),
		EntityTemplate.GetInitialFragmentValues(), Count, OutEntities);
}

void FRecallMassEntityManagerOps::CreateEntities_Internal(const FMassArchetypeHandle& ArchetypeHandle,
	const FMassArchetypeSharedFragmentValues& SharedFragmentValues, TConstArrayView<FInstancedStruct> FragmentValues,
	int32 Count, TArray<FMassEntityHandle>& OutEntities)
{
	const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext =
		EntityManager->BatchCreateEntities(ArchetypeHandle, SharedFragmentValues, Count, OutEntities);

	if (FragmentValues.Num() > 0)
	{
		for (const FMassArchetypeEntityCollection& EntityCollection : CreationContext->GetEntityCollections(*EntityManager))
		{
			EntityManager->BatchSetEntityFragmentValues(EntityCollection, FragmentValues);
		}
	}
}

FMassArchetypeSharedFragmentValues FRecallMassEntityManagerOps::ResolveSharedFragments(const FRecallSharedFragmentValuesSnapshot& Values) const
{
	FMassArchetypeSharedFragmentValues SharedFragmentValues;

	for (const uint32 SharedFragmentHash : Values.SharedFragmentsHashes)
	{
		SharedFragmentValues.Add(EntityManager->GetSharedFragmentByHashChecked(SharedFragmentHash));
	}

	for (const uint32 ConstSharedFragmentHash : Values.ConstSharedFragmentsHashes)
	{
		SharedFragmentValues.Add(EntityManager->GetConstSharedFragmentByHashChecked(ConstSharedFragmentHash));
	}

	SharedFragmentValues.Sort();
	return SharedFragmentValues;
}

void FRecallMassEntityManagerOps::SnapshotSharedFragments(const FMassArchetypeSharedFragmentValues& SharedFragmentValues,
	FRecallSharedFragmentValuesSnapshot& OutValues) const
{
	OutValues.SharedFragmentsHashes.Reset(SharedFragmentValues.GetSharedFragments().Num());
	OutValues.ConstSharedFragmentsHashes.Reset(SharedFragmentValues.GetConstSharedFragments().Num());

	for (const FSharedStruct& SharedFragment : SharedFragmentValues.GetSharedFragments())
	{
		OutValues.SharedFragmentsHashes.Add(EntityManager->GetSharedFragmentHashChecked(SharedFragment));
	}

	for (const FConstSharedStruct& ConstSharedFragment : SharedFragmentValues.GetConstSharedFragments())
	{
		OutValues.ConstSharedFragmentsHashes.Add(EntityManager->GetConstSharedFragmentHashChecked(ConstSharedFragment));
	}
}

FRecallArchetypeId FRecallMassEntityManagerOps::FindOrAddArchetype(const FMassArchetypeCompositionDescriptor& Composition)
{
	return FindOrAddArchetypeHandle(EntityManager->CreateArchetype(Composition));
}

FMassArchetypeCompositionDescriptor FRecallMassEntityManagerOps::GetArchetypeComposition(FRecallArchetypeId ArchetypeId) const
{
	return EntityManager->GetArchetypeComposition(GetArchetypeHandle(ArchetypeId));
}

int32 FRecallMassEntityManagerOps::GetArchetypeChunkCount(FRecallArchetypeId ArchetypeId) const
{
	return EntityManager->GetArchetypeChunkCount(GetArchetypeHandle(ArchetypeId));
}

void FRecallMassEntityManagerOps::GetChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex,
	FRecallSharedFragmentValuesSnapshot& OutValues) const
{
	SnapshotSharedFragments(EntityManager->GetArchetypeSharedFragmentValues(GetArchetypeHandle(ArchetypeId), ChunkIndex), OutValues);
}

void FRecallMassEntityManagerOps::EnsureChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex,
	const FRecallSharedFragmentValuesSnapshot& Values)
{
	EntityManager->EnsureArchetypeChunkSharedFragmentValues(GetArchetypeHandle(ArchetypeId), ChunkIndex, ResolveSharedFragments(Values));
}

void FRecallMassEntityManagerOps::GetEntityLocations(TArray<FRecallEntityLocation>& OutLocations, bool bWithIndices)
{
	const TArray<FMassEntityHandle> Entities = EntityManager->GetAllEntities();
	OutLocations.Reset(Entities.Num());

	// Entities of the same archetype are often contiguous, so remember the last archetype to skip the map lookup.
	FMassArchetypeHandle LastArchetypeHandle;
	FRecallArchetypeId LastArchetypeId = INDEX_NONE;

	for (const FMassEntityHandle& Entity : Entities)
	{
		FRecallEntityLocation& Location = OutLocations.AddDefaulted_GetRef();
		Location.Entity = Entity;

		const FMassArchetypeHandle ArchetypeHandle = EntityManager->GetArchetypeForEntity(Entity); // GetAllEntities only returns built entities
		if (LastArchetypeId == INDEX_NONE || ArchetypeHandle != LastArchetypeHandle)
		{
			LastArchetypeId = FindOrAddArchetypeHandle(ArchetypeHandle);
			LastArchetypeHandle = ArchetypeHandle;
		}
		Location.ArchetypeId = LastArchetypeId;

		if (bWithIndices)
		{
			EntityManager->GetArchetypeInternalIndexForEntity(Entity, ArchetypeHandle, Location.AbsoluteIndex, Location.ChunkIndex);
		}
	}
}

FRecallArchetypeId FRecallMassEntityManagerOps::FindEntityArchetype(const FMassEntityHandle& Entity) const
{
	const FMassArchetypeHandle ArchetypeHandle = EntityManager->GetArchetypeForEntity(Entity);
	const FRecallArchetypeId* ArchetypeId = ArchetypeHandle.IsValid() ? ArchetypeIds.Find(ArchetypeHandle) : nullptr;
	return ArchetypeId != nullptr ? *ArchetypeId : INDEX_NONE;
}

void FRecallMassEntityManagerOps::GetEntityIndexInArchetype(const FMassEntityHandle& Entity, FRecallArchetypeId ArchetypeId,
	int32& OutAbsoluteIndex, int32& OutChunkIndex) const
{
	EntityManager->GetArchetypeInternalIndexForEntity(Entity, GetArchetypeHandle(ArchetypeId), OutAbsoluteIndex, OutChunkIndex);
}

bool FRecallMassEntityManagerOps::IsEntityValid(const FMassEntityHandle& Entity) const
{
	return EntityManager->IsEntityValid(Entity);
}

FMassEntityHandle FRecallMassEntityManagerOps::ReserveEntity()
{
	return EntityManager->ReserveEntity();
}

void FRecallMassEntityManagerOps::ReleaseReservedEntity(const FMassEntityHandle& Entity)
{
	EntityManager->ReleaseReservedEntity(Entity);
}

void FRecallMassEntityManagerOps::RestoreEntitySerialNumber(FMassEntityHandle& Entity, int32 SerialNumber)
{
	EntityManager->RestoreEntitySerialNumber(Entity, SerialNumber);
}

void FRecallMassEntityManagerOps::BuildEntities(FRecallArchetypeId ArchetypeId, int32 ChunkIndex,
	const FRecallSharedFragmentValuesSnapshot& Values, TConstArrayView<FMassEntityHandle> Entities)
{
	if (Entities.Num() == 0)
	{
		return;
	}

	const FMassArchetypeHandle& ArchetypeHandle = GetArchetypeHandle(ArchetypeId);
	const FMassArchetypeSharedFragmentValues SharedFragmentValues = ResolveSharedFragments(Values);

	for (const FMassEntityHandle& Entity : Entities)
	{
		EntityManager->BuildEntity(Entity, ArchetypeHandle, SharedFragmentValues, false, ChunkIndex);
	}
}

void FRecallMassEntityManagerOps::CreateEntities(FRecallArchetypeId ArchetypeId, const FRecallSharedFragmentValuesSnapshot& Values,
	TConstArrayView<FInstancedStruct> FragmentValues, int32 Count, TArray<FMassEntityHandle>& OutEntities)
{
	CreateEntities_Internal(GetArchetypeHandle(ArchetypeId), ResolveSharedFragments(Values), FragmentValues, Count, OutEntities);
}

void FRecallMassEntityManagerOps::DestroyEntity(const FMassEntityHandle& Entity)
{
	EntityManager->DestroyEntity(Entity, false);
}

void FRecallMassEntityManagerOps::DestroyAllEntities()
{
	EntityManager->DestroyAllEntities();
}

void FRecallMassEntityManagerOps::GetEntityFragments(const FMassEntityHandle& Entity, TArray<FInstancedStruct>& OutFragments) const
{
	EntityManager->GetEntityData(Entity, OutFragments);
}

void FRecallMassEntityManagerOps::SetEntityFragments(const FMassEntityHandle& Entity, TConstArrayView<FInstancedStruct> Fragments)
{
	EntityManager->SetEntityFragmentValues(Entity, Fragments);
}

uint32 FRecallMassEntityManagerOps::AddSharedFragment(FConstStructView Fragment)
{
	const FSharedStruct& SharedFragment = EntityManager->GetOrCreateSharedFragment(*Fragment.GetScriptStruct(), Fragment.GetMemory());
	return EntityManager->GetSharedFragmentHashChecked(SharedFragment);
}

uint32 FRecallMassEntityManagerOps::AddConstSharedFragment(FConstStructView Fragment)
{
	const FConstSharedStruct& ConstSharedFragment = EntityManager->GetOrCreateConstSharedFragment(*Fragment.GetScriptStruct(), Fragment.GetMemory());
	return EntityManager->GetConstSharedFragmentHashChecked(ConstSharedFragment);
}

void FRecallMassEntityManagerOps::SaveSharedFragments(TMap<uint32, FInstancedStruct>& OutFragments) const
{
	const TMap<uint32, FSharedStruct> SharedFragments = EntityManager->GetSharedFragmentValuesMap();

	// The snapshot can hold the data of an older frame: keep its instances to reuse their memory
	for (auto It = OutFragments.CreateIterator(); It; ++It)
	{
		if (!SharedFragments.Contains(It.Key()))
		{
			It.RemoveCurrent();
		}
	}

	for (const TPair<uint32, FSharedStruct>& SharedFragment : SharedFragments)
	{
		FInstancedStruct& Instance = OutFragments.FindOrAdd(SharedFragment.Key);
		Instance.InitializeAs(SharedFragment.Value.GetScriptStruct(), SharedFragment.Value.GetMemory());
	}
}

void FRecallMassEntityManagerOps::RestoreSharedFragments(const TMap<uint32, FInstancedStruct>& Fragments)
{
	EntityManager->SetSharedFragments(Fragments);
}

void FRecallMassEntityManagerOps::ResetSharedFragments()
{
	EntityManager->ResetAllSharedFragments();
}

int32 FRecallMassEntityManagerOps::GetSerialNumberGenerator() const
{
	return EntityManager->GetSerialNumberGenerator();
}

void FRecallMassEntityManagerOps::SetSerialNumberGenerator(int32 SerialNumber)
{
	EntityManager->SetSerialNumberGenerator(SerialNumber);
}
