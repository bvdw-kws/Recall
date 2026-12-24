// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Entity/RecallTestEntityFragments.h"
#include "StateTree.h"
#include "StateTreeInstanceData.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "System/AI/RecallStateTreeSubsystem.h"

namespace Recall::StateTreeTests
{
	/** A state tree subsystem without world, saved and restored like the snapshots of the simulation. */
	struct FStateTreeTestScene
	{
		FStateTreeTestScene()
			: Subsystem(NewObject<URecallStateTreeSubsystem>(GetTransientPackage()))
			, StateTree(NewObject<UStateTree>(GetTransientPackage()))
		{
		}

		IRecallSimulationReactSystemInterface& Snapshots() { return *Subsystem; }

		void Save(FInstancedStruct& OutSnapshot) { Snapshots().Save(FRecallSnapshotContext(), OutSnapshot); }
		void Restore(const FInstancedStruct& Snapshot) { Snapshots().Restore(FRecallSnapshotContext(), Snapshot); }

		/** Instance with alternating A and B structs, one active frame and one global parameter. */
		FRecallStateTreeInstanceHandle Create(int32 Value, int32 StructCount = 2)
		{
			const FRecallStateTreeInstanceHandle Handle = Subsystem->AllocateInstanceData();
			Init(Handle, Value, StructCount);
			return Handle;
		}

		void Init(const FRecallStateTreeInstanceHandle& Handle, int32 Value, int32 StructCount)
		{
			TArray<FInstancedStruct> Structs;
			for (int32 Index = 0; Index < StructCount; Index++)
			{
				if (Index % 2 == 0)
				{
					FRecallTestFragmentA A;
					A.Value = Value + Index;
					Structs.Add(FInstancedStruct::Make(A));
				}
				else
				{
					FRecallTestFragmentB B;
					B.Counter = Value + Index;
					Structs.Add(FInstancedStruct::Make(B));
				}
			}

			FStateTreeInstanceData& InstanceData = *Subsystem->GetInstanceData(Handle);
			InstanceData.Init(*Subsystem, Structs);

			FStateTreeInstanceStorage& Storage = InstanceData.GetMutableStorage();
			FStateTreeExecutionFrame& Frame = Storage.GetMutableExecutionState().ActiveFrames.AddDefaulted_GetRef();
			Frame.StateTree = StateTree;
			Frame.FrameID = UE::StateTree::FActiveFrameID(Storage.GenerateUniqueId());

			FInstancedPropertyBag Parameters;
			Parameters.AddProperty(TEXT("Speed"), EPropertyBagPropertyType::Int32);
			Parameters.SetValueInt32(TEXT("Speed"), Value);
			Storage.SetGlobalParameters(Parameters.GetValue());
		}

		void SendEvent(const FRecallStateTreeInstanceHandle& Handle)
		{
			FStateTreeEvent Event;
			Event.Payload = FInstancedStruct::Make(FRecallTestFragmentA());
			Subsystem->SendStateTreeEvent(Handle, Event);
		}

		/** Everything the snapshot has to keep, readable in the test errors. */
		FString Describe(const FRecallStateTreeInstanceHandle& Handle)
		{
			const FStateTreeInstanceData* InstanceData = Subsystem->GetInstanceData(Handle);
			if (InstanceData == nullptr)
			{
				return TEXT("None");
			}

			FString Result;
			for (int32 Index = 0; Index < InstanceData->Num(); Index++)
			{
				const FConstStructView Struct = InstanceData->GetStruct(Index);
				if (const FRecallTestFragmentA* A = Struct.GetPtr<const FRecallTestFragmentA>())
				{
					Result += FString::Printf(TEXT("A%d "), A->Value);
				}
				else if (const FRecallTestFragmentB* B = Struct.GetPtr<const FRecallTestFragmentB>())
				{
					Result += FString::Printf(TEXT("B%lld "), B->Counter);
				}
			}

			const FStateTreeInstanceStorage& Storage = InstanceData->GetStorage();
			Result += FString::Printf(TEXT("Frames%d Events%d Id%u "), Storage.GetExecutionState().ActiveFrames.Num(),
				InstanceData->GetEventQueue().GetEventsView().Num(), Storage.GetUniqueIdGenerator());

			const FConstStructView Parameters = Storage.GetGlobalParameters();
			if (const UScriptStruct* ParametersType = Parameters.GetScriptStruct())
			{
				const FIntProperty* Speed = FindFProperty<FIntProperty>(ParametersType, TEXT("Speed"));
				Result += FString::Printf(TEXT("Speed%d"), Speed ? Speed->GetPropertyValue_InContainer(Parameters.GetMemory()) : -1);
			}
			return Result;
		}

		URecallStateTreeSubsystem* Subsystem;
		UStateTree* StateTree;
	};

	double GetMedian(TArray<double>& Values)
	{
		Values.Sort();
		return Values[Values.Num() / 2];
	}
}

using namespace Recall::StateTreeTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallStateTreeSnapshotRoundTripTest, "Recall.StateTree.Snapshot.RoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallStateTreeSnapshotRoundTripTest::RunTest(const FString& Parameters)
{
	FStateTreeTestScene Scene;
	const FRecallStateTreeInstanceHandle First = Scene.Create(10);
	FRecallStateTreeInstanceHandle Second = Scene.Create(20, 5);

	Scene.SendEvent(First);

	const FString FirstExpected = Scene.Describe(First);
	const FString SecondExpected = Scene.Describe(Second);

	FInstancedStruct Snapshot;
	Scene.Save(Snapshot);

	// A few frames of gameplay: changed, freed and created instances
	const FRecallStateTreeInstanceHandle SecondHandle = Second;
	Scene.Init(First, 100, 3);
	Scene.Subsystem->FreeInstanceData(Second);
	const FRecallStateTreeInstanceHandle Reused = Scene.Create(200, 1);
	const FRecallStateTreeInstanceHandle Third = Scene.Create(300);

	Scene.Restore(Snapshot);
	TestEqual(TEXT("First instance"), Scene.Describe(First), FirstExpected);
	TestEqual(TEXT("Second instance"), Scene.Describe(SecondHandle), SecondExpected);
	TestFalse(TEXT("Handle of the reused slot"), Scene.Subsystem->IsValidHandle(Reused));
	TestFalse(TEXT("Handle of the new slot"), Scene.Subsystem->IsValidHandle(Third));

	Scene.Restore(Snapshot);
	TestEqual(TEXT("First instance, restored twice"), Scene.Describe(First), FirstExpected);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallStateTreeSnapshotReusedTest, "Recall.StateTree.Snapshot.Reused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallStateTreeSnapshotReusedTest::RunTest(const FString& Parameters)
{
	FStateTreeTestScene Scene;
	const FRecallStateTreeInstanceHandle First = Scene.Create(10, 6);
	FRecallStateTreeInstanceHandle Second = Scene.Create(20, 4);
	const FRecallStateTreeInstanceHandle Third = Scene.Create(30);
	Scene.SendEvent(First);

	// The rollback frames are reused: this one holds the data of an older frame
	FInstancedStruct Snapshot;
	Scene.Save(Snapshot);

	Scene.Subsystem->GetInstanceData(First)->GetMutableEventQueue().Reset();
	Scene.Init(First, 40, 3);
	Scene.Init(Third, 50, 7);
	Scene.Subsystem->FreeInstanceData(Second);
	const FString FirstExpected = Scene.Describe(First);
	const FString ThirdExpected = Scene.Describe(Third);

	Scene.Save(Snapshot);
	Scene.Init(First, 60, 9);
	Scene.Init(Third, 70, 1);
	const FRecallStateTreeInstanceHandle Reused = Scene.Create(80);

	Scene.Restore(Snapshot);
	TestEqual(TEXT("First instance"), Scene.Describe(First), FirstExpected);
	TestEqual(TEXT("Third instance"), Scene.Describe(Third), ThirdExpected);

	// The free slot is available again
	TestTrue(TEXT("Same slot allocated"), Scene.Subsystem->AllocateInstanceData() == Reused);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallStateTreeSnapshotFreeSlotTest, "Recall.StateTree.Snapshot.FreeSlot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallStateTreeSnapshotFreeSlotTest::RunTest(const FString& Parameters)
{
	// Two clients do the same, but only one of them does a rollback while a slot is free
	auto Run = [](bool bRollback, FRecallStateTreeInstanceHandle& OutOld, FRecallStateTreeInstanceHandle& OutNew)
	{
		FStateTreeTestScene Scene;
		FRecallStateTreeInstanceHandle Handle = Scene.Create(10);
		OutOld = Handle;
		Scene.Subsystem->GetInstanceData(Handle)->GetMutableStorage().MarkDelegateAsBroadcasted(FStateTreeDelegateDispatcher());
		Scene.Subsystem->FreeInstanceData(Handle);

		if (bRollback)
		{
			FInstancedStruct Snapshot;
			Scene.Save(Snapshot);
			Scene.Restore(Snapshot);
		}

		OutNew = Scene.Create(20);
		const bool bHasDelegates = Scene.Subsystem->GetInstanceData(OutNew)->GetStorage().HasBroadcastedDelegates();
		return FString::Printf(TEXT("i: %d g: %d %s Delegates%d"), OutNew.GetIndex(), OutNew.GetGeneration(), *Scene.Describe(OutNew), bHasDelegates ? 1 : 0);
	};

	FRecallStateTreeInstanceHandle Old, New;
	const FString Expected = Run(false, Old, New);
	TestFalse(TEXT("The freed handle stays invalid"), Old == New);

	const FString Rollback = Run(true, Old, New);
	TestFalse(TEXT("The freed handle stays invalid after a rollback"), Old == New);
	TestEqual(TEXT("Same instance with and without rollback"), Rollback, Expected);
	return true;
}

//----------------------------------------------------------------------//
// Performance: the loop to iterate on the save/restore cost
//----------------------------------------------------------------------//

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallStateTreeSnapshotPerformanceTest, "Recall.StateTree.Snapshot.Performance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallStateTreeSnapshotPerformanceTest::RunTest(const FString& Parameters)
{
	constexpr int32 InstanceCount = 200;
	constexpr int32 StructCount = 30;
	constexpr int32 SnapshotCount = 8; // The rollback keeps a few frames and reuses the oldest one
	constexpr int32 Iterations = 200;
	constexpr double MaxMilliseconds = 1000.0; // Loose bound: only catches a pathological regression

	FStateTreeTestScene Scene;
	for (int32 Index = 0; Index < InstanceCount; Index++)
	{
		Scene.Create(Index, StructCount);
	}

	TArray<FInstancedStruct> Snapshots;
	Snapshots.SetNum(SnapshotCount);
	for (FInstancedStruct& Snapshot : Snapshots)
	{
		Scene.Save(Snapshot);
	}

	TArray<double> SaveTimes, RestoreTimes;
	for (int32 Iteration = 0; Iteration < Iterations; Iteration++)
	{
		FInstancedStruct& Snapshot = Snapshots[Iteration % SnapshotCount];

		const double SaveStart = FPlatformTime::Seconds();
		Scene.Save(Snapshot);
		const double RestoreStart = FPlatformTime::Seconds();
		Scene.Restore(Snapshot);
		const double RestoreEnd = FPlatformTime::Seconds();

		SaveTimes.Add((RestoreStart - SaveStart) * 1000.0);
		RestoreTimes.Add((RestoreEnd - RestoreStart) * 1000.0);
	}

	const double SaveMs = GetMedian(SaveTimes);
	const double RestoreMs = GetMedian(RestoreTimes);
	AddInfo(FString::Printf(TEXT("%d instances of %d structs, median: Save %.3f ms, Restore %.3f ms"),
		InstanceCount, StructCount, SaveMs, RestoreMs));

	TestTrue(TEXT("Save time"), SaveMs < MaxMilliseconds);
	TestTrue(TEXT("Restore time"), RestoreMs < MaxMilliseconds);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
