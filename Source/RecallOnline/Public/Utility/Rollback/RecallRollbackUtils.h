// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "System/Synchronization/RecallRollbackTypes.h"

class UWorld;

namespace Recall::Rollback::Utils
{
	/**
	 * Rollback rules, they only depend on their parameters
	 */

	/** Checks if a frame can be compared: its inputs must be confirmed, except for debug rollbacks */
	RECALLONLINE_API bool CanSyncFrame(const FRecallRollbackContext& Context, uint32 SyncFrame);

	/** Debug only, checks if a frame is recent enough to always be rolled back */
	RECALLONLINE_API bool ShouldForceRollback(const FRecallRollbackContext& Context, uint32 SyncFrame);

	/**
	 * Gets the frame that will be synced at the end of a replay.
	 * It is the last one replayed from confirmed inputs only, so the ones after still need to be saved.
	 */
	RECALLONLINE_API uint32 GetReplaySyncFrame(const FRecallRollbackContext& Context);

	/** Checks if the simulation should wait for the confirm frame, instead of running too far ahead of it */
	RECALLONLINE_API bool ShouldNetPause(uint32 CurrentFrame, uint32 ConfirmFrame, uint32 LastSyncedFrame, int32 RollbackFrameCount);

	/**
	 * Debug console variables
	 */

	RECALLONLINE_API bool DebugIsPauseRollback();
	RECALLONLINE_API bool DebugUseRollbackComparator();
	RECALLONLINE_API bool DebugUseRandomRollback();
	RECALLONLINE_API float DebugRandomRollbackTimer();
	RECALLONLINE_API bool DebugShouldValidateLastSyncedFrame();
	RECALLONLINE_API void DebugDumpSyncedFrame(const FRecallSynchronizationFrameComparator& Comparator);

	/** Number of frames to rollback every frame, 0 when disabled */
	RECALLONLINE_API int32 GetForceRollbackFrameCount();

	/** Creates the comparator of a frame from its latest known inputs */
	RECALLONLINE_API FRecallSynchronizationFrameComparator CreateFrameComparator(const UWorld* World, uint32 Frame);
}
