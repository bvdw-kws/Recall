// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "Utility/Rollback/RecallRollbackUtils.h"

#include "Engine/World.h"
#include "System/Input/RecallInputQueueSubsystem.h"
#include "System/Synchronization/RecallSynchronizationTypes.h"
#include "Utility/MultiWorld/RecallMultiWorldUtils.h"
#include "Utility/Player/RecallPlayerUtils.h"

#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
static int32 DebugForceRollbackFrames = 0;
static FAutoConsoleVariableRef CVarRecallSetRollbackFrames(
	TEXT("recall.rollback.SetRollbackFrames"),
	DebugForceRollbackFrames,
	TEXT("Force rollback every frame")
);

static bool bDebugPauseRollback = false;
static FAutoConsoleVariableRef CVarRecallPauseRollback(
	TEXT("recall.rollback.Pause"),
	bDebugPauseRollback,
	TEXT("Pause Rollback")
);

static bool bDebugRandomRollback = false;
static FAutoConsoleVariableRef CVarRecallRandomRollback(
	TEXT("recall.rollback.RandomRollback"),
	bDebugRandomRollback,
	TEXT("Random Rollback")
);

static  float DebugRandomRollbackTimerMin = 1.0f;
static FAutoConsoleVariableRef CVarRecallRandomRollbackTimerMin(
	TEXT("recall.rollback.RandomRollbackTimerMin"),
	DebugRandomRollbackTimerMin,
	TEXT("Random Rollback Timer Min")
);

static  float DebugRandomRollbackTimerMax = 5.0f;
static FAutoConsoleVariableRef CVarRecallRandomRollbackTimerMax(
	TEXT("recall.rollback.RandomRollbackTimerMax"),
	DebugRandomRollbackTimerMax,
	TEXT("Random Rollback Timer Max")
);

static bool bDebugRollbackComparator = false;
static FAutoConsoleVariableRef CVarRecallDebugRollbackComparator(
	TEXT("recall.rollback.RollbackComparator"),
	bDebugRollbackComparator,
	TEXT("Rollback Comparator")
);

static bool bDebugDumpSyncedFrame = false;
static FAutoConsoleVariableRef CVarRecallDumpSyncedFrame(
	TEXT("recall.rollback.DumpSyncedFrame"),
	bDebugDumpSyncedFrame,
	TEXT("Dump Synced Frame")
);

static bool bDebugValidateLastSyncedFrame = false;
static FAutoConsoleVariableRef CVarRecallValidateLastSyncedFrame(
	TEXT("recall.rollback.ValidateLastSyncedFrame"),
	bDebugValidateLastSyncedFrame,
	TEXT("Validate Last Synced Frame")
);
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT

namespace Recall::Rollback::Utils
{
	bool CanSyncFrame(const FRecallRollbackContext& Context, uint32 SyncFrame)
	{
		return SyncFrame <= Context.ConfirmFrame || Context.ForceRollbackFrameCount != 0;
	}

	bool ShouldForceRollback(const FRecallRollbackContext& Context, uint32 SyncFrame)
	{
		check(Context.CurrentFrame > SyncFrame);
		return static_cast<int32>(Context.CurrentFrame - SyncFrame) <= Context.ForceRollbackFrameCount;
	}

	uint32 GetReplaySyncFrame(const FRecallRollbackContext& Context)
	{
		uint32 LastReplayFrame = Context.CurrentFrame;

		if (Context.ForceRollbackFrameCount > 0)
		{
			// Keep enough frames for the next debug rollback
			const uint32 NumFramesToKeep = static_cast<uint32>(Context.ForceRollbackFrameCount);
			LastReplayFrame -= FMath::Min(LastReplayFrame, NumFramesToKeep);
		}

		return FMath::Min(LastReplayFrame, Context.ConfirmFrame);
	}

	bool ShouldNetPause(uint32 CurrentFrame, uint32 ConfirmFrame, uint32 LastSyncedFrame, int32 RollbackFrameCount)
	{
		if (RollbackFrameCount <= 0 || CurrentFrame <= ConfirmFrame)
		{
			return false;
		}

		const int32 ConfirmFrameDelta = static_cast<int32>(CurrentFrame - ConfirmFrame) + 1;

		// IMPORTANT: this must stay gated on ConfirmFrame, not on LastSyncedFrame directly, even
		// though CurrentFrame - LastSyncedFrame is the quantity that actually determines rollback
		// safety. LastSyncedFrame is only ever advanced from inside
		// the tick/step pipeline (URecallRollbackSubsystem::OnFrameSync ->
		// FRecallRollbackController::OnFrameSync), which itself only runs while NetPause is false (see
		// URecallMultiSimSubsystem::Tick gating StepCount on !IsNetPause). If we paused based on
		// CurrentFrame - LastSyncedFrame, both terms would freeze the instant NetPause engages and
		// the check would return the exact same "stay paused" result forever - a permanent deadlock,
		// since nothing would ever be able to advance LastSyncedFrame again to clear it.
		// ConfirmFrame, by contrast, is updated externally by incoming network confirmations
		// (URecallRollbackSubsystem::SetConfirmFrame) independent of the tick loop, so CurrentFrame - ConfirmFrame
		// keeps shrinking while paused and NetPause can clear once the network catches up; the next
		// real step then lets FRecallRollbackFrameManager::ProcessFrames flush LastSyncedFrame forward across the whole
		// confirmed backlog in one shot.
		//
		// Since LastSyncedFrame can lag ConfirmFrame by a few frames even in the steady state (frame
		// buffer promotion happens one step at a time), pause a bit earlier when that observed gap is
		// non-trivial - capped, so this margin can never fully substitute for ConfirmFrame's progress
		// and reintroduce the deadlock via cancellation.
		constexpr int32 MaxSyncLagMargin = 2;
		const int32 ObservedSyncLag = LastSyncedFrame < ConfirmFrame
			? FMath::Min(MaxSyncLagMargin, static_cast<int32>(ConfirmFrame - LastSyncedFrame))
			: 0;
		return ConfirmFrameDelta > RollbackFrameCount - ObservedSyncLag;
	}

	bool DebugIsPauseRollback()
	{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return bDebugPauseRollback;
#else // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return false;
#endif
	}

	bool DebugUseRollbackComparator()
	{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return bDebugRollbackComparator;
#else // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return false;
#endif
	}

	bool DebugUseRandomRollback()
	{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return bDebugRandomRollback;
#else // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return false;
#endif
	}

	float DebugRandomRollbackTimer()
	{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return FMath::FRandRange(DebugRandomRollbackTimerMin, DebugRandomRollbackTimerMax);
#else // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return 0.0f;
#endif
	}

	bool DebugShouldValidateLastSyncedFrame()
	{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return bDebugValidateLastSyncedFrame;
#else // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return false;
#endif
	}

	void DebugDumpSyncedFrame(const FRecallSynchronizationFrameComparator& Comparator)
	{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		if (bDebugDumpSyncedFrame)
		{
			UE_LOG(LogRecallRollback, Log, TEXT("SyncedFrame: %s"), *Comparator.ToString());
		}
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	}

	int32 GetForceRollbackFrameCount()
	{
#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return FMath::Max(0, DebugForceRollbackFrames);
#else // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		return 0;
#endif
	}

	FRecallSynchronizationFrameComparator CreateFrameComparator(const UWorld* World, uint32 Frame)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("Recall::Rollback::Utils::CreateFrameComparator"));
		QUICK_SCOPE_CYCLE_COUNTER(Recall_Rollback_CreateFrameComparator);

		FRecallSynchronizationFrameComparator FrameComparator;
		FrameComparator.Frame = Frame;

		const TArray<const UWorld*> Worlds = Recall::MultiWorld::Utils::GetMultiWorlds(World);

		for (const UWorld* NestedWorld : Worlds)
		{
			FRecallSynchronizationWorldComparator WorldComparator;

			if (URecallInputQueueSubsystem* InputSystem = UWorld::GetSubsystem<URecallInputQueueSubsystem>(NestedWorld))
			{
				const TArray<FString> PlayerIds = Recall::Player::Utils::FindPlayersInWorldAtFrame(NestedWorld, Frame);
				WorldComparator.PlayerInputs = InputSystem->GetFramePlayerInputs(Frame, PlayerIds, false);
				WorldComparator.PlayerInputs.Sort(
					[](const FRecallPlayerInput& lPlayerInput, const FRecallPlayerInput& rPlayerInput)
					{
						return lPlayerInput.PlayerId < rPlayerInput.PlayerId;
					}
				);
			}

			FrameComparator.WorldComparators.Add(WorldComparator);
		}

		return FrameComparator;
	}
}
