// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "RecallStateTreeSnapshotTypes.h"

#include "Async/ParallelFor.h"
#include "UObject/GarbageCollection.h"
#include "StateTree.h"

namespace
{
	/** The state tree IDs only hold their number but have no getter, searching it gets slower during the whole match. */
	template<typename IDType>
	uint32 GetUniqueIdValue(const IDType& ID)
	{
		static_assert(sizeof(IDType) == sizeof(uint32) && std::is_trivially_copyable_v<IDType>, "The ID should only hold its number");
		uint32 Value = 0;
		FMemory::Memcpy(&Value, &ID, sizeof(Value));
		return Value;
	}

	/** Flags the unused instances, to not search every instance in the free list. */
	TBitArray<> MakeFreeInstanceFlags(const TArray<int32>& Freelist, int32 InstanceCount)
	{
		TBitArray<> Flags(false, InstanceCount);
		for (const int32 Index : Freelist)
		{
			if (Flags.IsValidIndex(Index))
			{
				Flags[Index] = true;
			}
		}
		return Flags;
	}
}

//----------------------------------------------------------------------//
// FRecallStateTreeActiveStatesSnapshot
//----------------------------------------------------------------------//
void FRecallStateTreeActiveStatesSnapshot::Save(const FStateTreeActiveStates& ActiveStates)
{
	StateIDs.SetNum(ActiveStates.NumStates);

	for (int32 StateIndex = 0; StateIndex < ActiveStates.NumStates; ++StateIndex)
	{
		StateIDs[StateIndex] = GetUniqueIdValue(ActiveStates.StateIDs[StateIndex]);
	}
}

void FRecallStateTreeActiveStatesSnapshot::Restore(FStateTreeActiveStates& ActiveStates) const
{
	for (int32 StateIndex = 0; StateIndex < ActiveStates.NumStates; ++StateIndex)
	{
		ActiveStates.StateIDs[StateIndex] = UE::StateTree::FActiveStateID(StateIDs[StateIndex]);
	}
}

//----------------------------------------------------------------------//
// FRecallStateTreeActiveFrameSnapshot
//----------------------------------------------------------------------//
void FRecallStateTreeActiveFrameSnapshot::Save(const FStateTreeExecutionFrame& ActiveFrame)
{
	// Without a conversion to string, this is done for every state tree of every snapshot
	StateTreePath = FSoftObjectPath(ActiveFrame.StateTree.Get());

	FrameID = GetUniqueIdValue(ActiveFrame.FrameID);

	NumCurrentlyActiveStates = ActiveFrame.ActiveStates.NumStates;
	ActiveTasksStatus = ActiveFrame.ActiveTasksStatus;
	ActiveNodeIndex = ActiveFrame.ActiveNodeIndex.AsInt32();

	ActiveStates.Save(ActiveFrame.ActiveStates);
}

void FRecallStateTreeActiveFrameSnapshot::Restore(FStateTreeExecutionFrame& ActiveFrame) const
{
	if (!ActiveFrame.StateTree)
	{
		ActiveFrame.StateTree = Cast<UStateTree>(StateTreePath.ResolveObject());
		ensureAlwaysMsgf(ActiveFrame.StateTree,
			TEXT("%hs Failed to resolve state tree: %s"), __FUNCTION__, *StateTreePath.ToString());
	}

	ActiveFrame.FrameID = UE::StateTree::FActiveFrameID(FrameID);
	ActiveFrame.ActiveStates.NumStates = NumCurrentlyActiveStates;
	ActiveFrame.ActiveTasksStatus = ActiveTasksStatus;
	ActiveFrame.ActiveNodeIndex = ActiveNodeIndex == INDEX_NONE ? FStateTreeIndex16::Invalid : FStateTreeIndex16(ActiveNodeIndex);

	ActiveStates.Restore(ActiveFrame.ActiveStates);
}

//----------------------------------------------------------------------//
// FRecallStateTreeInstanceDataArraySnapshot
//----------------------------------------------------------------------//
void FRecallStateTreeInstanceDataArraySnapshot::Restore(UObject& InOwner, FRecallStateTreeInstanceDataItem& Item) const
{
	Item.Generation = Generation;

	// Init copies the structs
	TArray<FConstStructView> StructViews;
	StructViews.Reserve(Structs.Num());
	for (const FInstancedStruct& Struct : Structs)
	{
		StructViews.Add(FConstStructView(Struct));
	}

	Item.InstanceData = FStateTreeInstanceData();
	Item.InstanceData.Init(InOwner, StructViews);
	Item.InstanceData.GetMutableStorage().GetMutableExecutionState() = ExecutionState;

	Item.InstanceData.GetMutableStorage().SetUniqueIdGenerator(UniqueIdGenerator);
	
	for (int32 ActiveFrameIndex = 0; ActiveFrameIndex < ActiveFrames.Num(); ActiveFrameIndex++)
	{
		FStateTreeExecutionState& ItemExecState = Item.InstanceData.GetMutableStorage().GetMutableExecutionState();
		check(ItemExecState.ActiveFrames.IsValidIndex(ActiveFrameIndex))

		// State tree might not have been loaded yet when the snapshot was deserialized.
		FStateTreeExecutionFrame& ActiveFrame = ItemExecState.ActiveFrames[ActiveFrameIndex];
		ActiveFrames[ActiveFrameIndex].Restore(ActiveFrame);
	}
	
	for (const FStateTreeEvent& Event : Events)
	{
		Item.InstanceData.GetMutableEventQueue().SendEvent(&InOwner, Event.Tag, Event.Payload, Event.Origin);
	}

	for (const FStateTreeTransitionRequest& TransitionRequest : TransitionRequests)
	{
		Item.InstanceData.GetMutableStorage().AddTransitionRequest(&InOwner, TransitionRequest);
	}

	// Item.InstanceData was freshly constructed above, so BroadcastedDelegates is already empty here.
	for (const FStateTreeDelegateDispatcher& Dispatcher : BroadcastedDelegates)
	{
		Item.InstanceData.GetMutableStorage().MarkDelegateAsBroadcasted(Dispatcher);
	}

	Item.InstanceData.GetMutableStorage().SetGlobalParameters(GlobalParameters.GetValue());

	// Restore ExecutionRuntimeData (new in 5.8, transient — not populated by Init).
	TArray<FConstStructView> RuntimeViews;
	RuntimeViews.Reserve(ExecutionRuntimeStructs.Num());
	for (const FInstancedStruct& S : ExecutionRuntimeStructs)
	{
		RuntimeViews.Add(FConstStructView(S));
	}
	FStateTreeInstanceStorage& Storage = Item.InstanceData.GetMutableStorage();
	Storage.GetMutableExecutionRuntimeData().Init(&InOwner, RuntimeViews, {});

	// Rebuild ExecutionRuntimeDataInfos from restored ActiveFrames so AddExecutionRuntimeData
	// deduplication stays consistent and won't re-append data on future frame setups.
	Storage.ResetExecutionRuntimeDataInfos();
	const FStateTreeExecutionState& RestoredExecState = Storage.GetExecutionState();
	TSet<const UStateTree*> RegisteredTrees;
	for (const FStateTreeExecutionFrame& Frame : RestoredExecState.ActiveFrames)
	{
		if (Frame.StateTree && Frame.ExecutionRuntimeIndexBase.IsValid() && !RegisteredTrees.Contains(Frame.StateTree))
		{
			Storage.AddExecutionRuntimeDataInfo(FObjectKey(Frame.StateTree), Frame.ExecutionRuntimeIndexBase.Get());
			RegisteredTrees.Add(Frame.StateTree);
		}
	}
}

void FRecallStateTreeInstanceDataArraySnapshot::Save(const FRecallStateTreeInstanceDataItem& Item)
{
	check(Item.InstanceData.IsOwningEventQueue());

	Generation = Item.Generation;

	Structs.SetNum(Item.InstanceData.Num());

	for (int32 StructIndex = 0; StructIndex < Item.InstanceData.Num(); StructIndex++)
	{
		checkf(!Item.InstanceData.IsObject(StructIndex),
			TEXT("%hs: StateTree instance data contains a UObject-wrapped instance (FStateTreeInstanceObjectWrapper) at index %d. "
				"The snapshot only copies struct instance data by value; UObject instances are not supported."),
			__FUNCTION__, StructIndex);

		const FConstStructView SrcStruct = Item.InstanceData.GetStruct(StructIndex);
		Structs[StructIndex].InitializeAs(SrcStruct.GetScriptStruct(), SrcStruct.GetMemory());
	}

	ExecutionState = Item.InstanceData.GetStorage().GetExecutionState();

	UniqueIdGenerator = Item.InstanceData.GetStorage().GetUniqueIdGenerator();
	
	ActiveFrames.SetNum(ExecutionState.ActiveFrames.Num());

	for (int32 ActiveFrameIndex = 0; ActiveFrameIndex < ExecutionState.ActiveFrames.Num(); ActiveFrameIndex++)
	{
		const FStateTreeExecutionFrame& ActiveFrame = ExecutionState.ActiveFrames[ActiveFrameIndex];
		ActiveFrames[ActiveFrameIndex].Save(ActiveFrame);
	}

	const TConstArrayView<FStateTreeSharedEvent> EventsView = Item.InstanceData.GetEventQueue().GetEventsView();
	Events.SetNum(EventsView.Num());

	for (int32 EventIndex = 0; EventIndex < EventsView.Num(); EventIndex++)
	{
		checkf(EventsView[EventIndex].IsValid(), TEXT("Invalid state tree event"));
		Events[EventIndex] = *EventsView[EventIndex].Get();
	}

	TransitionRequests = Item.InstanceData.GetStorage().GetTransitionRequests();

	// Non-destructive read: steal then immediately re-mark so the live instance data is unaffected.
	FStateTreeInstanceStorage& MutableStorage = const_cast<FRecallStateTreeInstanceDataItem&>(Item).InstanceData.GetMutableStorage();
	BroadcastedDelegates = MutableStorage.StealBroadcastedDelegates();
	for (const FStateTreeDelegateDispatcher& Dispatcher : BroadcastedDelegates)
	{
		MutableStorage.MarkDelegateAsBroadcasted(Dispatcher);
	}

	const FConstStructView GlobalParametersView = Item.InstanceData.GetStorage().GetGlobalParameters();

	// The wrapper gives access to the value of the property bag
	FRecallInstancedPropertyBagWrapper InstancedPropertyBag;
	static_cast<FInstancedPropertyBag&>(InstancedPropertyBag) = MoveTemp(GlobalParameters);
	InstancedPropertyBag.GetMutableValue().InitializeAs(GlobalParametersView.GetScriptStruct(), GlobalParametersView.GetMemory());
	GlobalParameters = MoveTemp(static_cast<FInstancedPropertyBag&>(InstancedPropertyBag));

	const UE::StateTree::InstanceData::FInstanceContainer& RuntimeData = Item.InstanceData.GetStorage().GetExecutionRuntimeData();
	ExecutionRuntimeStructs.SetNum(RuntimeData.Num());
	for (int32 i = 0; i < RuntimeData.Num(); i++)
	{
		const FConstStructView Src = RuntimeData.GetStruct(i);
		ExecutionRuntimeStructs[i].InitializeAs(Src.GetScriptStruct(), Src.GetMemory());
	}
}

void FRecallStateTreeInstanceDataArraySnapshot::RestoreUnused(FRecallStateTreeInstanceDataItem& Item) const
{
	Item = FRecallStateTreeInstanceDataItem();
	Item.Generation = Generation;
}

void FRecallStateTreeInstanceDataArraySnapshot::SaveUnused(const FRecallStateTreeInstanceDataItem& Item)
{
	*this = FRecallStateTreeInstanceDataArraySnapshot();
	Generation = Item.Generation;
}

//----------------------------------------------------------------------//
// FRecallStateTreeInstanceDataSnapshot
//----------------------------------------------------------------------//
constexpr int32 RecallStateTreeInstancePerThread = 20;

void FRecallStateTreeInstanceDataSnapshot::GetInstanceDataArray(UObject& InOwner, TArray<FRecallStateTreeInstanceDataItem, TFixedAllocator<RECALL_STATE_TREE_INSTANCE_MAX>>& InstanceDataArray) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("FRecallStateTreeInstanceDataSnapshot::GetInstanceDataArray"));

	// Restoring resolves objects by name (state tree path, property bag types) with FindObject, from the
	// step thread and the ParallelFor workers below. FindObject is illegal while the game thread is garbage
	// collecting, so block GC until the restore is complete.
	FGCScopeGuard GCScopeGuard;
	
	InstanceDataArray.SetNum(ItemSnapshots.Num(), EAllowShrinking::No);

	const int32 ThreadCount = (InstanceDataArray.Num() / RecallStateTreeInstancePerThread) + 1;
	const TBitArray<> FreeInstances = MakeFreeInstanceFlags(InstanceDataFreelist, InstanceDataArray.Num());
	
	ParallelFor(ThreadCount, [&](int32 ThreadIndex)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("FRecallStateTreeInstanceDataSnapshot::GetInstanceDataArray ParallelFor"));

			const int32 StartIndex = RecallStateTreeInstancePerThread * ThreadIndex;
			const int32 EndIndex = FMath::Min(StartIndex + RecallStateTreeInstancePerThread, InstanceDataArray.Num());
		
			for (int32 Index = StartIndex; Index < EndIndex; Index++)
			{
				if (!FreeInstances[Index])
				{
					ItemSnapshots[Index].Restore(InOwner, InstanceDataArray[Index]);
				}
				else
				{
					ItemSnapshots[Index].RestoreUnused(InstanceDataArray[Index]);
				}
			}
		}
	);
}

void FRecallStateTreeInstanceDataSnapshot::SetInstanceDataArray(const TArray<FRecallStateTreeInstanceDataItem, TFixedAllocator<RECALL_STATE_TREE_INSTANCE_MAX>>& InstanceDataArray)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("FRecallStateTreeInstanceDataSnapshot::SetInstanceDataArray"));
	
	// Keep the items of the previous snapshot to reuse their memory
	ItemSnapshots.SetNum(InstanceDataArray.Num(), EAllowShrinking::No);

	const int32 ThreadCount = (InstanceDataArray.Num() / RecallStateTreeInstancePerThread) + 1;
	const TBitArray<> FreeInstances = MakeFreeInstanceFlags(InstanceDataFreelist, InstanceDataArray.Num());

	ParallelFor(ThreadCount, [&](int32 ThreadIndex)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("FRecallStateTreeInstanceDataSnapshot::SetInstanceDataArray ParallelFor"));

			const int32 StartIndex = RecallStateTreeInstancePerThread * ThreadIndex;
			const int32 EndIndex = FMath::Min(StartIndex + RecallStateTreeInstancePerThread, InstanceDataArray.Num());

			for (int32 Index = StartIndex; Index < EndIndex; Index++)
			{
				if (!FreeInstances[Index])
				{
					ItemSnapshots[Index].Save(InstanceDataArray[Index]);
				}
				else
				{
					ItemSnapshots[Index].SaveUnused(InstanceDataArray[Index]);
				}
			}
		}
	);
}
