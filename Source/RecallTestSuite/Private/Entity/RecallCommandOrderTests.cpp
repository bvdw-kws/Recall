// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "CoreMinimal.h"
#include "Entity/RecallTestCommandProcessors.h"
#include "MassCommandBuffer.h"
#include "MassEntityManager.h"
#include "MassExecutionContext.h"
#include "MassExecutor.h"
#include "MassProcessingContext.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

URecallTestCommandProcessor::URecallTestCommandProcessor()
{
	bAutoRegisterWithProcessingPhases = false;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::All);
}

void URecallTestCommandProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	FPlatformProcess::Sleep(WaitSeconds);
	Context.Defer().PushCommand<FMassDeferredSetCommand>([Id = Id, ExecutedIds = ExecutedIds](FMassEntityManager&)
	{
		ExecutedIds->Add(Id);
	});
}

#if WITH_DEV_AUTOMATION_TESTS

namespace Recall::CommandOrderTests
{
	static TSharedRef<FMassEntityManager> MakeEntityManager()
	{
		TSharedRef<FMassEntityManager> EntityManager = MakeShareable(new FMassEntityManager());
		FMassEntityManagerStorageInitParams InitParams;
		InitParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
		EntityManager->Initialize(InitParams);
		return EntityManager;
	}
}

// The commands of processors running in parallel must run in graph order, not in the order the processors finish
// (engine patch mass-command-buffer-deterministic-order).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallCommandOrderParallelTest, "Recall.Entity.CommandOrder.ParallelProcessors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallCommandOrderParallelTest::RunTest(const FString& Parameters)
{
	constexpr int32 ProcessorCount = 4;

	const TSharedRef<FMassEntityManager> EntityManager = Recall::CommandOrderTests::MakeEntityManager();
	const TSharedPtr<TArray<int32>> ExecutedIds = MakeShared<TArray<int32>>();

	TArray<TStrongObjectPtr<URecallTestCommandProcessor>> Processors;
	TArray<FMassProcessorOrderInfo> SortedProcessors;
	TArray<int32> ExpectedIds;
	for (int32 Id = 0; Id < ProcessorCount; Id++)
	{
		URecallTestCommandProcessor* Processor = NewObject<URecallTestCommandProcessor>(GetTransientPackage());
		Processor->Id = Id;
		Processor->WaitSeconds = 0.02f * static_cast<float>(ProcessorCount - Id); // The first one finishes last
		Processor->ExecutedIds = ExecutedIds;
		Processor->CallInitialize(GetTransientPackage(), EntityManager);
		Processors.Emplace(Processor);

		FMassProcessorOrderInfo& OrderInfo = SortedProcessors.AddDefaulted_GetRef();
		OrderInfo.Name = Processor->GetFName();
		OrderInfo.Processor = Processor;
		OrderInfo.NodeType = FMassProcessorOrderInfo::EDependencyNodeType::Processor;
		OrderInfo.SequenceIndex = 0;

		ExpectedIds.Add(Id);
	}

	const TStrongObjectPtr<UMassCompositeProcessor> Composite(NewObject<UMassCompositeProcessor>(GetTransientPackage()));
	Composite->BuildFlatProcessingGraph(SortedProcessors);

	const FGraphEventRef Event = UE::Mass::Executor::TriggerParallelTasks(*Composite, FMassProcessingContext(EntityManager, 0.0f),
		[]() {}, ENamedThreads::GameThread);
	FTaskGraphInterface::Get().WaitUntilTaskCompletes(Event, ENamedThreads::GameThread);

	TestTrue(TEXT("Commands run in graph order"), *ExecutedIds == ExpectedIds);

	EntityManager->Deinitialize();
	return true;
}

// Commands of different types and same priority must run in the order they are pushed. The type index the engine uses
// depends on the first use of every type in the process, so both push orders are checked.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallCommandOrderPushTest, "Recall.Entity.CommandOrder.PushOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallCommandOrderPushTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FMassEntityManager> EntityManager = Recall::CommandOrderTests::MakeEntityManager();
	TArray<int32> ExecutedIds;

	auto PushRemove = [&ExecutedIds](FMassCommandBuffer& CommandBuffer, int32 Id)
	{
		CommandBuffer.PushCommand<FMassDeferredRemoveCommand>([&ExecutedIds, Id](FMassEntityManager&) { ExecutedIds.Add(Id); });
	};
	auto PushDestroy = [&ExecutedIds](FMassCommandBuffer& CommandBuffer, int32 Id)
	{
		CommandBuffer.PushCommand<FMassDeferredDestroyCommand>([&ExecutedIds, Id](FMassEntityManager&) { ExecutedIds.Add(Id); });
	};

	// Several flushes of the same buffer, because it keeps its command instances
	for (int32 FlushIndex = 0; FlushIndex < 2; FlushIndex++)
	{
		ExecutedIds.Reset();
		PushRemove(EntityManager->Defer(), 0);
		PushDestroy(EntityManager->Defer(), 1);
		EntityManager->FlushCommands();
		TestTrue(TEXT("Remove then destroy"), ExecutedIds == TArray<int32>({ 0, 1 }));

		ExecutedIds.Reset();
		PushDestroy(EntityManager->Defer(), 0);
		PushRemove(EntityManager->Defer(), 1);
		EntityManager->FlushCommands();
		TestTrue(TEXT("Destroy then remove"), ExecutedIds == TArray<int32>({ 0, 1 }));
	}

	// Commands moved from another buffer
	ExecutedIds.Reset();
	{
		FMassCommandBuffer CommandBuffer;
		PushDestroy(CommandBuffer, 0);
		PushRemove(CommandBuffer, 1);
		EntityManager->Defer().MoveAppend(CommandBuffer);
	}
	{
		FMassCommandBuffer CommandBuffer;
		PushRemove(CommandBuffer, 2);
		PushDestroy(CommandBuffer, 3);
		EntityManager->Defer().MoveAppend(CommandBuffer);
	}
	EntityManager->FlushCommands();
	TestTrue(TEXT("Appended buffers"), ExecutedIds == TArray<int32>({ 0, 1, 2, 3 }));

	EntityManager->Deinitialize();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
