// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "System/Synchronization/RecallRollbackFrameManager.h"

#include "Utility/Rollback/RecallRollbackUtils.h"

const FRecallRollbackFrame* FRecallRollbackFrameManager::FindFrame(uint32 Frame) const
{
	for (int32 FrameIndex = 0; FrameIndex < FrameBuffer.Num(); ++FrameIndex)
	{
		if (FrameBuffer[FrameIndex].Comparator.Frame == Frame)
		{
			return &FrameBuffer[FrameIndex];
		}
	}

	return nullptr;
}

void FRecallRollbackFrameManager::Reset(uint32 Frame)
{
	RemoveFrames();
	LastSyncedFrame = Frame;
}

void FRecallRollbackFrameManager::RemoveFrames()
{
	FrameBuffer.Reset();
}

void FRecallRollbackFrameManager::RemoveFramesAfter(uint32 Frame)
{
	while (!FrameBuffer.IsEmpty() && FrameBuffer.Last().Comparator.Frame > Frame)
	{
		FrameBuffer.Pop();
	}
}

FRecallRollbackFrame& FRecallRollbackFrameManager::AddFrame(const FRecallSynchronizationFrameComparator& Comparator)
{
	checkf(FrameBuffer.IsEmpty() || FrameBuffer.Last().Comparator.Frame < Comparator.Frame,
		TEXT("%hs Frames should be ordered, can't add frame %d"), __FUNCTION__, Comparator.Frame);

	FRecallRollbackFrame& NewFrame = FrameBuffer.Add_GetRef();
	NewFrame.Comparator = Comparator;
	return NewFrame;
}

TOptional<FRecallRollbackRequest> FRecallRollbackFrameManager::ProcessFrames(const FRecallRollbackContext& Context,
	TFunctionRef<ERecallRollbackReason(const FRecallRollbackFrame&)> GetRollbackReason)
{
	TOptional<FRecallRollbackRequest> Rollback;
	int32 SyncedFrameIndex = INDEX_NONE;

	for (int32 FrameIndex = 0; FrameIndex < FrameBuffer.Num(); ++FrameIndex)
	{
		const FRecallRollbackFrame& Frame = FrameBuffer[FrameIndex];
		const uint32 SyncFrame = Frame.Comparator.Frame;
		checkf(SyncFrame < Context.CurrentFrame, TEXT("%hs SyncFrame (%d) should be less than CurrentFrame (%d)"),
			__FUNCTION__, SyncFrame, Context.CurrentFrame);

		// Already synced
		if (SyncFrame <= LastSyncedFrame)
		{
			continue;
		}

		if (!Recall::Rollback::Utils::CanSyncFrame(Context, SyncFrame))
		{
			break;
		}

		const ERecallRollbackReason Reason = GetRollbackReason(Frame);
		if (Reason != ERecallRollbackReason::None)
		{
			Rollback = FRecallRollbackRequest{ Reason, Frame.Snapshot };
			break;
		}

		Recall::Rollback::Utils::DebugDumpSyncedFrame(Frame.Comparator);
		SyncedFrameIndex = FrameIndex;
	}

	if (SyncedFrameIndex != INDEX_NONE)
	{
		AdvanceLastSyncedFrame(SyncedFrameIndex);
	}

	return Rollback;
}

void FRecallRollbackFrameManager::ForceSyncToFrame(uint32 TargetFrame)
{
	for (int32 FrameIndex = FrameBuffer.Num() - 1; FrameIndex >= 0; --FrameIndex)
	{
		if (FrameBuffer[FrameIndex].Comparator.Frame <= TargetFrame)
		{
			AdvanceLastSyncedFrame(FrameIndex);
			return;
		}
	}
}

void FRecallRollbackFrameManager::AdvanceLastSyncedFrame(int32 FrameIndex)
{
	const uint32 SyncFrame = FrameBuffer[FrameIndex].Comparator.Frame;
	if (SyncFrame > LastSyncedFrame)
	{
		UE_LOG(LogRecallRollback, Verbose, TEXT("%hs LastSyncedFrame %d -> %d"), __FUNCTION__, LastSyncedFrame, SyncFrame);
		LastSyncedFrame = SyncFrame;

		// The frames before the last synced one will never be restored
		FrameBuffer.PopFront(FrameIndex);
	}
}
