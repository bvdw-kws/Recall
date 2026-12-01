// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "System/Synchronization/RecallRollbackSubsystem.h"

#include "Engine/World.h"
#include "Settings/RecallSimulationSettings.h"
#include "Subsystems/SubsystemCollection.h"
#include "System/Simulation/Insight/RecallSimulationInsightSubsystem.h"
#include "System/Simulation/RecallMultiSimSubsystem.h"
#include "System/Snapshot/RecallMultiSimSnapshotSubsystem.h"
#include "System/Synchronization/RecallSynchronizationContainerSubsystem.h"
#include "Utility/MultiWorld/RecallMultiWorldUtils.h"
#include "Utility/Player/RecallPlayerUtils.h"
#include "Utility/Rollback/RecallRollbackUtils.h"
#include "Utility/Simulation/RecallSimulationUtils.h"

URecallRollbackSubsystem::URecallRollbackSubsystem()
	: Super()
{
}

void URecallRollbackSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Collection.InitializeDependency<URecallMultiSimSubsystem>();
	Collection.InitializeDependency<URecallMultiSimSnapshotSubsystem>();
	Recall::MultiWorld::Utils::InitializeMultiWorldDependency(Collection);
	Collection.InitializeDependency<URecallSimulationInsightSubsystem>();
	Collection.InitializeDependency<URecallSynchronizationContainerSubsystem>();

	ContainerSystem = UWorld::GetSubsystem<URecallSynchronizationContainerSubsystem>(GetWorld());
	MultiSimSystem = UWorld::GetSubsystem<URecallMultiSimSubsystem>(GetWorld());
	MultiSimSnapshotSystem = UWorld::GetSubsystem<URecallMultiSimSnapshotSubsystem>(GetWorld());
	SimInsightSystem = UWorld::GetSubsystem<URecallSimulationInsightSubsystem>(GetWorld());

	// Initialize configuration
	if (ContainerSystem.IsValid())
	{
		Config.SetContainerSystem(ContainerSystem);
		const URecallSimulationSettings* SimulationSettings = GetDefault<URecallSimulationSettings>();
		Config.SetRollbackFrameCount(SimulationSettings->RollbackFrameCount);
	}

	if (MultiSimSystem.IsValid())
	{
		MultiSimSystem->GetOnFrameSyncEvent().AddUObject(this, &ThisClass::OnFrameSync);
	}
}

void URecallRollbackSubsystem::Deinitialize()
{
	Super::Deinitialize();

	if (MultiSimSystem.IsValid())
	{
		MultiSimSystem->GetOnFrameSyncEvent().RemoveAll(this);
	}
}

void URecallRollbackSubsystem::Reset()
{
	ResetSyncedFrame(0);
}

void URecallRollbackSubsystem::Save(const FRecallSnapshotContext& Context, FInstancedStruct& OutSnapshot)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallRollbackSubsystem::Save"));
}

void URecallRollbackSubsystem::Restore(const FRecallSnapshotContext& Context, const FInstancedStruct& InSnapshot)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallRollbackSubsystem::Restore"));

	if (!Recall::MultiWorld::Utils::IsMainWorld(this))
	{
		return;
	}

	if (Context.IsSnapshot())
	{
		ResetSyncedFrame(Context.Frame);
	}
}

uint32 URecallRollbackSubsystem::GetLastSyncedFrame() const
{
	if (!IsRollbackEnabled())
	{
		return Config.GetConfirmFrame();
	}
	
	return Controller.GetLastSyncedFrame();
}

void URecallRollbackSubsystem::OnFrameSync(uint32 Frame)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallRollbackSubsystem::OnFrameSync"));
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Rollback_OnFrameSync);

	// A replay always has to be completed
	if (IsPauseRollback() && !IsDuringRollback())
	{
		return;
	}

	DebugBeforeFrameSync(Frame);

	FRecallRollbackContext Context;
	Context.CurrentFrame = Frame;
	Context.ConfirmFrame = Config.GetConfirmFrame();
	Context.ForceRollbackFrameCount = Config.GetForceRollbackFrameCount();

#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	const uint32 PreviousLastSyncedFrame = Controller.GetLastSyncedFrame();
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT

	switch (Controller.OnFrameSync(*this, Context))
	{
	case ERecallRollbackEvent::None:
		if (!IsDuringRollback())
		{
			UpdateNetPause(Frame);
		}
		break;

	case ERecallRollbackEvent::Begin:
		Config.SetRollback(true);
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		DebugManager.SetupRollbackComparator(Controller.GetLastSyncedFrame(), Frame, SimInsightSystem.Get());
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		break;

	case ERecallRollbackEvent::End:
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		// Compare from the same frame as when the rollback began
		DebugManager.HandleRollbackComparison(Frame, PreviousLastSyncedFrame, SimInsightSystem.Get());
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		Config.SetRollback(false);
		UpdateNetPause(Frame);
		OnRollbackEnd.Broadcast();
		break;
	}
}

FRecallSynchronizationFrameComparator URecallRollbackSubsystem::CreateFrameComparator(uint32 Frame) const
{
	return Recall::Rollback::Utils::CreateFrameComparator(GetWorld(), Frame);
}

void URecallRollbackSubsystem::SaveSnapshot(FRecallMultiSimSnapshot& OutSnapshot)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallRollbackSubsystem::SaveSnapshot"));
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Rollback_SaveSnapshot);

	if (MultiSimSnapshotSystem.IsValid())
	{
		MultiSimSnapshotSystem->TakeQuickSnapshot(OutSnapshot, Recall::SnapshotReason::Rollback);
	}
}

bool URecallRollbackSubsystem::ExecuteRollback(const FRecallRollbackRequest& Rollback, uint32 CurrentFrame)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallRollbackSubsystem::ExecuteRollback"));

	const FRecallMultiSimSnapshot& Snapshot = *Rollback.Snapshot;
	checkf(CurrentFrame > Snapshot.Frame, TEXT("%hs Can only rollback to a previous frame"), __FUNCTION__);
	const int32 NumStepFrames = static_cast<int32>(CurrentFrame - Snapshot.Frame);

#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	const int32 MaxStepCount = Recall::Simulation::Utils::GetMaxStepCount(GetWorld());
	ensureAlwaysMsgf(NumStepFrames <= MaxStepCount,
		TEXT("Rollback %d frames exceeds max step count %d"), NumStepFrames, MaxStepCount);

	const FString LocalPlayerId = Recall::Player::Utils::GetLocalPlayerId(GetWorld());
	UE_LOG(LogRecallRollback, Log,
		TEXT("Rollback [%s] (%s), replay %d frames from frame %d until frame %d (ConfirmFrame: %d, LastSyncedFrame: %d)"),
		*LocalPlayerId, LexToString(Rollback.Reason), NumStepFrames + 1, Snapshot.Frame, CurrentFrame,
		Config.GetConfirmFrame(), Controller.GetLastSyncedFrame());
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT

	if (!MultiSimSystem.IsValid() || !MultiSimSnapshotSystem.IsValid() ||
		!MultiSimSnapshotSystem->LoadQuickSnapshot(Snapshot, Recall::SnapshotReason::Rollback))
	{
		UE_LOG(LogRecallRollback, Error, TEXT("%hs Failed to restore frame %d"), __FUNCTION__, Snapshot.Frame);
		return false;
	}

	MultiSimSystem->Rollback_Step(NumStepFrames);
	return true;
}

bool URecallRollbackSubsystem::DebugShouldRollback()
{
	bool bIsFrameSynced = true;
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	DebugManager.ApplyDebugOverrides(bIsFrameSynced);
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	return !bIsFrameSynced;
}

void URecallRollbackSubsystem::DebugBeforeFrameSync(uint32 Frame)
{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	if (IsDuringRollback())
	{
		return;
	}

	DebugManager.UpdateTimer(Recall::Simulation::Utils::GetFixedDeltaTime(this));

	if (Recall::Rollback::Utils::DebugShouldValidateLastSyncedFrame())
	{
		if (const FRecallRollbackFrame* LastSyncedFrame = Controller.FindLastSyncedFrame())
		{
			ensureAlwaysMsgf(LastSyncedFrame->Comparator == CreateFrameComparator(LastSyncedFrame->Comparator.Frame),
				TEXT("Synced frames should stay synced"));
		}
	}
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
}

bool URecallRollbackSubsystem::IsRollbackEnabled() const
{
	const int32 RollbackFrameCount = Config.GetRollbackFrameCount();
	const int32 ForceRollbackFrameCount = Config.GetForceRollbackFrameCount();
	if (RollbackFrameCount == 0 && ForceRollbackFrameCount == 0)
	{
		return false;
	}

	return true;
}

bool URecallRollbackSubsystem::IsPauseRollback() const
{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	if (Recall::Rollback::Utils::DebugIsPauseRollback())
	{
		return true;
	}
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT

	if (bPauseRollback)
	{
		return true;
	}

	if (!IsRollbackEnabled())
	{
		return true;
	}
	
	return false;
}

void URecallRollbackSubsystem::SetPauseRollback(bool bPause)
{ 
	bPauseRollback = bPause; 
}

void URecallRollbackSubsystem::ForceLastSyncedFrame(uint32 Frame)
{
	if (IsRollbackEnabled())
	{
		UE_LOG(LogRecallRollback, Verbose,
			TEXT("%hs LastSyncedFrame %d -> %d (ConfirmFrame: %d)"),
			__FUNCTION__, Controller.GetLastSyncedFrame(), Frame, Config.GetConfirmFrame());

		// We fake a replay so simulation events are skipped.
		Controller.ReplayUntil(Frame);
	}
}

void URecallRollbackSubsystem::ResetSyncedFrame(uint32 Frame)
{
	Config.SetConfirmFrame(Frame);
	Config.SetRollback(false);
	Controller.Reset(Frame);
}

void URecallRollbackSubsystem::SetConfirmFrame(uint32 Frame)
{
	Config.SetConfirmFrame(Frame);
	UpdateNetPause(Recall::Simulation::Utils::GetFrame(GetWorld()));
}

uint32 URecallRollbackSubsystem::GetConfirmFrame() const
{
	return Config.GetConfirmFrame();
}

bool URecallRollbackSubsystem::SaveLastSyncedSnapshot(TArray<uint8>& OutSnapshotMemory) const
{
	if (const FRecallRollbackFrame* LastSyncedFrame = Controller.FindLastSyncedFrame())
	{
		URecallMultiSimSnapshotSubsystem::SerializeSnapshot(*LastSyncedFrame->Snapshot, OutSnapshotMemory);
		return true;
	}

	return false;
}

void URecallRollbackSubsystem::LoadLastSyncedSnapshot(const TArray<uint8>& SnapshotMemory) const
{
	if (MultiSimSnapshotSystem.IsValid())
	{
		MultiSimSnapshotSystem->LoadSnapshot(SnapshotMemory);
	}
}

int32 URecallRollbackSubsystem::GetRollbackFrameCount() const
{
	return Config.GetRollbackFrameCount();
}

bool URecallRollbackSubsystem::ShouldNetPause() const
{
	const uint32 CurrentFrame = Recall::Simulation::Utils::GetFrame(GetWorld());
	return Config.ShouldNetPause(CurrentFrame, Controller.GetLastSyncedFrame());
}

void URecallRollbackSubsystem::UpdateNetPause(uint32 Frame)
{
	Config.SetNetPause(Frame, Controller.GetLastSyncedFrame());
}
