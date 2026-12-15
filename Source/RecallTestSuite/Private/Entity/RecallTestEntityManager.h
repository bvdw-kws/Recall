// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "StructUtils/StructUtilsTypes.h"
#include "System/Entity/RecallEntityManagerOps.h"
#include "System/Entity/Snapshot/RecallEntitySnapshotTypes.h"

#include <atomic>

/**
 * Pure C++ model of the Mass entity storage behind IRecallEntityManagerOps, to simulate entities (any number, no
 * Mass, no world) in the entity automation tests. It mirrors the Mass semantics the snapshot restore relies on
 * (Recall.Entity.Fake.MatchesMass checks it against a real FMassEntityManager):
 * - entity index 0 is reserved, serial numbers start at 1, a batch creation uses a single serial number;
 * - freed indices are reused smallest first (the engine patch keeps Mass's free list ordered);
 * - destroying an entity moves the last entity of its chunk into the hole;
 * - empty chunks are kept, with the shared fragment values of their last entities, except trailing ones which are removed;
 * - a batch creation fills the first chunks with room and equivalent shared values, then appends chunks;
 * - an entity built into an explicit chunk is appended to it (an empty chunk takes the new shared values).
 * Fragments are stored as FInstancedStruct, shared fragments by the CRC of their value.
 * Every operation is counted, so tests can check how much work a restore does.
 */
class FRecallTestEntityManager final : public IRecallEntityManagerOps
{
public:
	struct FCallCounts
	{
		std::atomic<int32> GetEntityLocations{ 0 };
		std::atomic<int32> GetEntityFragments{ 0 };
		std::atomic<int32> SetEntityFragments{ 0 };
		std::atomic<int32> ReserveEntity{ 0 };
		std::atomic<int32> ReleaseReservedEntity{ 0 };
		std::atomic<int32> BuildEntities{ 0 };
		std::atomic<int32> BuiltEntities{ 0 };
		std::atomic<int32> CreatedEntities{ 0 };
		std::atomic<int32> DestroyEntity{ 0 };

		void Reset()
		{
			GetEntityLocations = 0; GetEntityFragments = 0; SetEntityFragments = 0; ReserveEntity = 0; ReleaseReservedEntity = 0;
			BuildEntities = 0; BuiltEntities = 0; CreatedEntities = 0; DestroyEntity = 0;
		}
	};

	explicit FRecallTestEntityManager(int32 InDefaultChunkCapacity = 64)
		: DefaultChunkCapacity(InDefaultChunkCapacity)
	{
		check(DefaultChunkCapacity > 0);
		Slots.AddDefaulted(); // Index 0 is never used, like in Mass
		Slots[0].bInUse = true;
	}

	/** Mutable: const operations are counted too. */
	mutable FCallCounts Calls;

	/** Chunk capacity of archetypes created from now on, e.g. to match the capacity Mass gives a composition. */
	TFunction<int32(const FMassArchetypeCompositionDescriptor&)> ChunkCapacityOverride;

	int32 GetChunkCapacity(FRecallArchetypeId ArchetypeId) const { return Archetypes[ArchetypeId].ChunkCapacity; }
	int32 GetChunkEntityCount(FRecallArchetypeId ArchetypeId, int32 ChunkIndex) const { return Archetypes[ArchetypeId].Chunks[ChunkIndex].Entities.Num(); }

	/** Move a built entity to the archetype with an extra element (like adding a tag in Mass), keeping its handle and fragments. */
	void AddElementToEntity(const FMassEntityHandle& Entity, const UScriptStruct* ElementType)
	{
		FSlot& Slot = GetSlotChecked(Entity);
		check(Slot.ArchetypeId != INDEX_NONE);

		FMassArchetypeCompositionDescriptor Composition = Archetypes[Slot.ArchetypeId].Composition;
		Composition.Add(ElementType);
		const FRecallArchetypeId NewArchetypeId = FindOrAddArchetype(Composition);
		if (NewArchetypeId == Slot.ArchetypeId)
		{
			return;
		}

		const FRecallSharedFragmentValuesSnapshot Values = Archetypes[Slot.ArchetypeId].Chunks[Slot.ChunkIndex].Values;
		TArray<FInstancedStruct> Fragments = MoveTemp(Slot.Fragments);
		RemoveFromChunk(Entity.Index);

		AddToChunk(Entity.Index, NewArchetypeId, FindChunkForSingleAdd(NewArchetypeId, Values), Values);
		InitFragments(Slot, Archetypes[NewArchetypeId]);
		for (FInstancedStruct& Fragment : Slot.Fragments)
		{
			if (const FInstancedStruct* OldFragment = Fragments.FindByPredicate([&Fragment](const FInstancedStruct& Other) { return Other.GetScriptStruct() == Fragment.GetScriptStruct(); }))
			{
				Fragment = *OldFragment;
			}
		}
	}

	//----------------------------------------------------------------------//
	// IRecallEntityManagerOps
	//----------------------------------------------------------------------//

	virtual FRecallArchetypeId FindOrAddArchetype(const FMassArchetypeCompositionDescriptor& Composition) override
	{
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < Archetypes.Num(); ArchetypeIndex++)
		{
			if (Archetypes[ArchetypeIndex].Composition.IsEquivalent(Composition))
			{
				return ArchetypeIndex;
			}
		}

		FArchetype& Archetype = Archetypes.AddDefaulted_GetRef();
		Archetype.Composition = Composition;
		Archetype.ChunkCapacity = ChunkCapacityOverride ? ChunkCapacityOverride(Composition) : DefaultChunkCapacity;
		check(Archetype.ChunkCapacity > 0);

		TArray<const UScriptStruct*> ElementTypes;
		Composition.GetElementsBitSet().ExportTypes(ElementTypes);
		for (const UScriptStruct* ElementType : ElementTypes)
		{
			if (ElementType != nullptr && ElementType->IsChildOf(FMassFragment::StaticStruct()))
			{
				Archetype.FragmentTypes.Add(ElementType);
			}
		}

		return Archetypes.Num() - 1;
	}

	virtual FMassArchetypeCompositionDescriptor GetArchetypeComposition(FRecallArchetypeId ArchetypeId) const override
	{
		return Archetypes[ArchetypeId].Composition;
	}

	virtual int32 GetArchetypeChunkCount(FRecallArchetypeId ArchetypeId) const override
	{
		return Archetypes[ArchetypeId].Chunks.Num();
	}

	virtual void GetChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, FRecallSharedFragmentValuesSnapshot& OutValues) const override
	{
		OutValues = Archetypes[ArchetypeId].Chunks[ChunkIndex].Values;
	}

	virtual void EnsureChunkSharedFragments(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values) override
	{
		FArchetype& Archetype = Archetypes[ArchetypeId];
		const bool bExisted = Archetype.Chunks.IsValidIndex(ChunkIndex);
		EmplaceChunksUntil(Archetype, ChunkIndex, Values);

		FChunk& Chunk = Archetype.Chunks[ChunkIndex];
		if (bExisted && Chunk.Entities.Num() == 0 && !AreEquivalent(Chunk.Values, Values))
		{
			Chunk.Values = Values;
		}
	}

	virtual void GetEntityLocations(TArray<FRecallEntityLocation>& OutLocations, bool bWithIndices) override
	{
		Calls.GetEntityLocations++;

		OutLocations.Reset(Slots.Num());
		for (int32 EntityIndex = 1; EntityIndex < Slots.Num(); EntityIndex++)
		{
			const FSlot& Slot = Slots[EntityIndex];
			if (!Slot.bInUse || Slot.ArchetypeId == INDEX_NONE) // Like Mass, reserved entities are left out
			{
				continue;
			}

			FRecallEntityLocation& Location = OutLocations.AddDefaulted_GetRef();
			Location.Entity = MakeHandle(EntityIndex);
			Location.ArchetypeId = Slot.ArchetypeId;
			if (bWithIndices)
			{
				Location.ChunkIndex = Slot.ChunkIndex;
				Location.AbsoluteIndex = GetAbsoluteIndex(Slot);
			}
		}
	}

	virtual FRecallArchetypeId FindEntityArchetype(const FMassEntityHandle& Entity) const override
	{
		return IsEntityValid(Entity) ? Slots[Entity.Index].ArchetypeId : INDEX_NONE;
	}

	virtual void GetEntityIndexInArchetype(const FMassEntityHandle& Entity, FRecallArchetypeId ArchetypeId, int32& OutAbsoluteIndex, int32& OutChunkIndex) const override
	{
		const FSlot& Slot = GetSlotChecked(Entity);
		checkf(Slot.ArchetypeId == ArchetypeId, TEXT("%hs Entity %s is not in archetype %d"), __FUNCTION__, *Entity.DebugGetDescription(), ArchetypeId);
		OutChunkIndex = Slot.ChunkIndex;
		OutAbsoluteIndex = GetAbsoluteIndex(Slot);
	}

	virtual bool IsEntityValid(const FMassEntityHandle& Entity) const override
	{
		return Entity.Index > 0 && Slots.IsValidIndex(Entity.Index) && Slots[Entity.Index].bInUse && Slots[Entity.Index].SerialNumber == Entity.SerialNumber;
	}

	virtual FMassEntityHandle ReserveEntity() override
	{
		Calls.ReserveEntity++;

		const int32 EntityIndex = FreeList.Num() > 0 ? FreeList.Pop(EAllowShrinking::No) : Slots.AddDefaulted();
		FSlot& Slot = Slots[EntityIndex];
		Slot.bInUse = true;
		Slot.SerialNumber = NextSerialNumber++;
		return MakeHandle(EntityIndex);
	}

	virtual void ReleaseReservedEntity(const FMassEntityHandle& Entity) override
	{
		Calls.ReleaseReservedEntity++;

		const FSlot& Slot = GetSlotChecked(Entity);
		checkf(Slot.ArchetypeId == INDEX_NONE, TEXT("%hs Entity %s is built"), __FUNCTION__, *Entity.DebugGetDescription());
		FreeSlot(Entity.Index);
	}

	virtual void RestoreEntitySerialNumber(FMassEntityHandle& Entity, int32 SerialNumber) override
	{
		FSlot& Slot = GetSlotChecked(Entity);
		checkf(Slot.ArchetypeId == INDEX_NONE, TEXT("%hs Entity %s is built"), __FUNCTION__, *Entity.DebugGetDescription());
		Slot.SerialNumber = SerialNumber;
		Entity.SerialNumber = SerialNumber;
	}

	virtual void BuildEntities(FRecallArchetypeId ArchetypeId, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values,
		TConstArrayView<FMassEntityHandle> Entities) override
	{
		Calls.BuildEntities++;
		Calls.BuiltEntities += Entities.Num();

		FArchetype& Archetype = Archetypes[ArchetypeId];
		for (const FMassEntityHandle& Entity : Entities)
		{
			FSlot& Slot = GetSlotChecked(Entity);
			checkf(Slot.ArchetypeId == INDEX_NONE, TEXT("%hs Entity %s is already built"), __FUNCTION__, *Entity.DebugGetDescription());

			int32 TargetChunkIndex = ChunkIndex;
			if (TargetChunkIndex == INDEX_NONE)
			{
				TargetChunkIndex = FindChunkForSingleAdd(ArchetypeId, Values);
			}
			else
			{
				const bool bExisted = Archetype.Chunks.IsValidIndex(TargetChunkIndex);
				EmplaceChunksUntil(Archetype, TargetChunkIndex, Values);
				if (bExisted && Archetype.Chunks[TargetChunkIndex].Entities.Num() == 0)
				{
					Archetype.Chunks[TargetChunkIndex].Values = Values;
				}
			}

			AddToChunk(Entity.Index, ArchetypeId, TargetChunkIndex, Values);
			InitFragments(Slot, Archetype);
		}
	}

	virtual void CreateEntities(FRecallArchetypeId ArchetypeId, const FRecallSharedFragmentValuesSnapshot& Values,
		TConstArrayView<FInstancedStruct> FragmentValues, int32 Count, TArray<FMassEntityHandle>& OutEntities) override
	{
		Calls.CreatedEntities += Count;

		// Batch acquire: a single serial number, free indices first (smallest first), then new ones
		const int32 SerialNumber = NextSerialNumber++;
		const int32 FromFreeList = FMath::Min(Count, FreeList.Num());
		const int32 FirstEntity = OutEntities.Num();
		for (int32 FreeIndex = FreeList.Num() - 1; FreeIndex >= FreeList.Num() - FromFreeList; FreeIndex--)
		{
			OutEntities.Add(FMassEntityHandle(FreeList[FreeIndex], SerialNumber));
		}
		FreeList.RemoveAt(FreeList.Num() - FromFreeList, FromFreeList, EAllowShrinking::No);
		for (int32 NewIndex = FromFreeList; NewIndex < Count; NewIndex++)
		{
			OutEntities.Add(FMassEntityHandle(Slots.AddDefaulted(), SerialNumber));
		}

		// Batch add: first chunks with room and equivalent values (an empty one is recycled), then new chunks
		FArchetype& Archetype = Archetypes[ArchetypeId];
		int32 ChunkIndex = 0;
		for (int32 EntityIndex = FirstEntity; EntityIndex < OutEntities.Num(); EntityIndex++)
		{
			while (ChunkIndex < Archetype.Chunks.Num()
				&& (Archetype.Chunks[ChunkIndex].Entities.Num() >= Archetype.ChunkCapacity || !AreEquivalent(Archetype.Chunks[ChunkIndex].Values, Values)))
			{
				ChunkIndex++;
			}
			if (ChunkIndex == Archetype.Chunks.Num())
			{
				Archetype.Chunks.AddDefaulted_GetRef().Values = Values;
			}
			else if (Archetype.Chunks[ChunkIndex].Entities.Num() == 0)
			{
				Archetype.Chunks[ChunkIndex].Values = Values;
			}

			const FMassEntityHandle& Entity = OutEntities[EntityIndex];
			FSlot& Slot = Slots[Entity.Index];
			Slot.bInUse = true;
			Slot.SerialNumber = SerialNumber;
			AddToChunk(Entity.Index, ArchetypeId, ChunkIndex, Values);
			InitFragments(Slot, Archetype);
			SetFragments(Slot, FragmentValues);
		}
	}

	virtual void DestroyEntity(const FMassEntityHandle& Entity) override
	{
		Calls.DestroyEntity++;

		const FSlot& Slot = GetSlotChecked(Entity);
		if (Slot.ArchetypeId != INDEX_NONE)
		{
			RemoveFromChunk(Entity.Index);
		}
		FreeSlot(Entity.Index);
	}

	virtual void DestroyAllEntities() override
	{
		// Like Mass, reserved entities are left alone
		for (int32 EntityIndex = 1; EntityIndex < Slots.Num(); EntityIndex++)
		{
			if (Slots[EntityIndex].bInUse && Slots[EntityIndex].ArchetypeId != INDEX_NONE)
			{
				DestroyEntity(MakeHandle(EntityIndex));
			}
		}
	}

	virtual void GetEntityFragments(const FMassEntityHandle& Entity, TArray<FInstancedStruct>& OutFragments) const override
	{
		Calls.GetEntityFragments++;

		const FSlot& Slot = GetSlotChecked(Entity);
		checkf(Slot.ArchetypeId != INDEX_NONE, TEXT("%hs Entity %s is not built"), __FUNCTION__, *Entity.DebugGetDescription());
		OutFragments = Slot.Fragments;
	}

	virtual void SetEntityFragments(const FMassEntityHandle& Entity, TConstArrayView<FInstancedStruct> Fragments) override
	{
		Calls.SetEntityFragments++;
		SetFragments(GetSlotChecked(Entity), Fragments);
	}

	virtual uint32 AddSharedFragment(FConstStructView Fragment) override
	{
		const uint32 Hash = UE::StructUtils::GetStructCrc32(Fragment);
		if (!SharedFragments.Contains(Hash))
		{
			SharedFragments.Add(Hash, FInstancedStruct(Fragment));
			if (!DefaultSharedFragments.Contains(Fragment.GetScriptStruct()))
			{
				DefaultSharedFragments.Add(Fragment.GetScriptStruct(), FInstancedStruct(Fragment));
			}
		}
		return Hash;
	}

	virtual uint32 AddConstSharedFragment(FConstStructView Fragment) override
	{
		const uint32 Hash = UE::StructUtils::GetStructCrc32(Fragment);
		ConstSharedFragments.FindOrAdd(Hash, FInstancedStruct(Fragment));
		return Hash;
	}

	virtual void SaveSharedFragments(TMap<uint32, FInstancedStruct>& OutFragments) const override
	{
		OutFragments = SharedFragments;
	}

	virtual void RestoreSharedFragments(const TMap<uint32, FInstancedStruct>& Fragments) override
	{
		for (TPair<uint32, FInstancedStruct>& SharedFragment : SharedFragments)
		{
			const FInstancedStruct* NewValue = Fragments.Find(SharedFragment.Key);
			SharedFragment.Value = NewValue != nullptr ? *NewValue : DefaultSharedFragments.FindChecked(SharedFragment.Value.GetScriptStruct());
		}
	}

	virtual void ResetSharedFragments() override
	{
		RestoreSharedFragments({});
	}

	virtual int32 GetSerialNumberGenerator() const override
	{
		return NextSerialNumber;
	}

	virtual void SetSerialNumberGenerator(int32 SerialNumber) override
	{
		NextSerialNumber = SerialNumber;
	}

private:
	struct FSlot
	{
		int32 SerialNumber = 0;
		bool bInUse = false;
		FRecallArchetypeId ArchetypeId = INDEX_NONE;
		int32 ChunkIndex = INDEX_NONE;
		int32 IndexInChunk = INDEX_NONE;
		TArray<FInstancedStruct> Fragments;
	};

	struct FChunk
	{
		TArray<int32> Entities;
		FRecallSharedFragmentValuesSnapshot Values;
	};

	struct FArchetype
	{
		FMassArchetypeCompositionDescriptor Composition;
		TArray<const UScriptStruct*> FragmentTypes;
		int32 ChunkCapacity = 0;
		TArray<FChunk> Chunks;
	};

	static bool AreEquivalent(const FRecallSharedFragmentValuesSnapshot& A, const FRecallSharedFragmentValuesSnapshot& B)
	{
		auto SameSet = [](TArray<uint32> L, TArray<uint32> R)
		{
			L.Sort();
			R.Sort();
			return L == R;
		};
		return SameSet(A.SharedFragmentsHashes, B.SharedFragmentsHashes) && SameSet(A.ConstSharedFragmentsHashes, B.ConstSharedFragmentsHashes);
	}

	FMassEntityHandle MakeHandle(int32 EntityIndex) const
	{
		return FMassEntityHandle(EntityIndex, Slots[EntityIndex].SerialNumber);
	}

	FSlot& GetSlotChecked(const FMassEntityHandle& Entity)
	{
		checkf(IsEntityValid(Entity), TEXT("Invalid entity %s"), *Entity.DebugGetDescription());
		return Slots[Entity.Index];
	}

	const FSlot& GetSlotChecked(const FMassEntityHandle& Entity) const
	{
		checkf(IsEntityValid(Entity), TEXT("Invalid entity %s"), *Entity.DebugGetDescription());
		return Slots[Entity.Index];
	}

	int32 GetAbsoluteIndex(const FSlot& Slot) const
	{
		return Slot.ChunkIndex * Archetypes[Slot.ArchetypeId].ChunkCapacity + Slot.IndexInChunk;
	}

	static void EmplaceChunksUntil(FArchetype& Archetype, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values)
	{
		while (!Archetype.Chunks.IsValidIndex(ChunkIndex))
		{
			Archetype.Chunks.AddDefaulted_GetRef().Values = Values;
		}
	}

	/** Mass's GetOrAddChunk: first non empty chunk with room and equivalent values, else the first empty chunk, else a new chunk. */
	int32 FindChunkForSingleAdd(FRecallArchetypeId ArchetypeId, const FRecallSharedFragmentValuesSnapshot& Values)
	{
		FArchetype& Archetype = Archetypes[ArchetypeId];
		int32 EmptyChunkIndex = INDEX_NONE;
		for (int32 ChunkIndex = 0; ChunkIndex < Archetype.Chunks.Num(); ChunkIndex++)
		{
			const FChunk& Chunk = Archetype.Chunks[ChunkIndex];
			if (Chunk.Entities.Num() == 0)
			{
				EmptyChunkIndex = EmptyChunkIndex == INDEX_NONE ? ChunkIndex : EmptyChunkIndex;
			}
			else if (Chunk.Entities.Num() < Archetype.ChunkCapacity && AreEquivalent(Chunk.Values, Values))
			{
				return ChunkIndex;
			}
		}

		if (EmptyChunkIndex != INDEX_NONE)
		{
			Archetype.Chunks[EmptyChunkIndex].Values = Values;
			return EmptyChunkIndex;
		}

		Archetype.Chunks.AddDefaulted_GetRef().Values = Values;
		return Archetype.Chunks.Num() - 1;
	}

	void AddToChunk(int32 EntityIndex, FRecallArchetypeId ArchetypeId, int32 ChunkIndex, const FRecallSharedFragmentValuesSnapshot& Values)
	{
		FChunk& Chunk = Archetypes[ArchetypeId].Chunks[ChunkIndex];
		FSlot& Slot = Slots[EntityIndex];
		Slot.ArchetypeId = ArchetypeId;
		Slot.ChunkIndex = ChunkIndex;
		Slot.IndexInChunk = Chunk.Entities.Add(EntityIndex);
	}

	/** Mass's RemoveEntityInternal: the last entity of the chunk moves into the hole. */
	void RemoveFromChunk(int32 EntityIndex)
	{
		FSlot& Slot = Slots[EntityIndex];
		FChunk& Chunk = Archetypes[Slot.ArchetypeId].Chunks[Slot.ChunkIndex];

		const int32 LastEntityIndex = Chunk.Entities.Last();
		Chunk.Entities[Slot.IndexInChunk] = LastEntityIndex;
		Slots[LastEntityIndex].IndexInChunk = Slot.IndexInChunk;
		Chunk.Entities.Pop(EAllowShrinking::No);

		// Like Mass, trailing empty chunks are removed (the others are kept so the absolute indices stay valid)
		TArray<FChunk>& Chunks = Archetypes[Slot.ArchetypeId].Chunks;
		while (Chunks.Num() > 0 && Chunks.Last().Entities.Num() == 0)
		{
			Chunks.Pop(EAllowShrinking::No);
		}

		Slot.ArchetypeId = INDEX_NONE;
		Slot.ChunkIndex = INDEX_NONE;
		Slot.IndexInChunk = INDEX_NONE;
		Slot.Fragments.Reset();
	}

	/** Free list kept in descending order so the smallest index is reused first (engine patch AddOrderedEntityFreeIndexHelper). */
	void FreeSlot(int32 EntityIndex)
	{
		FSlot& Slot = Slots[EntityIndex];
		Slot = FSlot();

		if (FreeList.Num() == 0 || EntityIndex < FreeList.Last())
		{
			FreeList.Add(EntityIndex);
		}
		else
		{
			const int32 InsertIndex = FreeList.IndexOfByPredicate([EntityIndex](int32 FreeIndex) { return FreeIndex < EntityIndex; });
			FreeList.Insert(EntityIndex, InsertIndex);
		}
	}

	static void InitFragments(FSlot& Slot, const FArchetype& Archetype)
	{
		Slot.Fragments.Reset(Archetype.FragmentTypes.Num());
		for (const UScriptStruct* FragmentType : Archetype.FragmentTypes)
		{
			Slot.Fragments.AddDefaulted_GetRef().InitializeAs(FragmentType);
		}
	}

	static void SetFragments(FSlot& Slot, TConstArrayView<FInstancedStruct> Fragments)
	{
		for (const FInstancedStruct& Fragment : Fragments)
		{
			FInstancedStruct* Target = Slot.Fragments.FindByPredicate([&Fragment](const FInstancedStruct& Other) { return Other.GetScriptStruct() == Fragment.GetScriptStruct(); });
			if (ensureMsgf(Target != nullptr, TEXT("Fragment %s is not in the entity's archetype"), *GetNameSafe(Fragment.GetScriptStruct())))
			{
				*Target = Fragment;
			}
		}
	}

	int32 DefaultChunkCapacity;
	TArray<FSlot> Slots;
	TArray<int32> FreeList;
	int32 NextSerialNumber = 1;
	TArray<FArchetype> Archetypes;
	TMap<uint32, FInstancedStruct> SharedFragments;
	TMap<const UScriptStruct*, FInstancedStruct> DefaultSharedFragments;
	TMap<uint32, FInstancedStruct> ConstSharedFragments;
};
