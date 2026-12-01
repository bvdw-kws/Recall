// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "RecallRollbackTypes.h"

/**
 * Keeps the last synced frame and the ones after it, and decides when a rollback is needed.
 * Every frame has a snapshot, so any of them can be restored.
 */
class RECALLONLINE_API FRecallRollbackFrameManager
{
public:
	FRecallRollbackFrameManager() = default;

	// Non-copyable
	FRecallRollbackFrameManager(const FRecallRollbackFrameManager&) = delete;
	FRecallRollbackFrameManager& operator=(const FRecallRollbackFrameManager&) = delete;

	uint32 GetLastSyncedFrame() const { return LastSyncedFrame; }

	const FRecallRollbackFrameBuffer& GetFrameBuffer() const { return FrameBuffer; }
	FRecallRollbackFrame* GetLastFrame() { return FrameBuffer.IsEmpty() ? nullptr : &FrameBuffer.Last(); }
	const FRecallRollbackFrame* FindFrame(uint32 Frame) const;
	bool IsFull() const { return FrameBuffer.Num() == RECALL_ROLLBACK_FRAME_BUFFER; }

	/** Removes all the frames and restarts from a synced frame. */
	void Reset(uint32 Frame);

	/** Removes all the frames without changing the last synced frame. */
	void RemoveFrames();

	/** Removes the frames that will be simulated again. */
	void RemoveFramesAfter(uint32 Frame);

	/** Adds a new frame, its snapshot memory is reused and should be filled by the caller. */
	FRecallRollbackFrame& AddFrame(const FRecallSynchronizationFrameComparator& Comparator);

	/** Advances the last synced frame through the confirmed frames, until one of them needs a rollback. */
	TOptional<FRecallRollbackRequest> ProcessFrames(const FRecallRollbackContext& Context,
		TFunctionRef<ERecallRollbackReason(const FRecallRollbackFrame&)> GetRollbackReason);

	/** Advances the last synced frame to the newest frame that is not past the target, without comparing it. */
	void ForceSyncToFrame(uint32 TargetFrame);

private:
	FRecallRollbackFrameBuffer FrameBuffer;
	uint32 LastSyncedFrame = 0;

	void AdvanceLastSyncedFrame(int32 FrameIndex);
};
