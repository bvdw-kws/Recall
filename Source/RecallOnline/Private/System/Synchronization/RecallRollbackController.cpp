// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "System/Synchronization/RecallRollbackController.h"

#include "Utility/Rollback/RecallRollbackUtils.h"

void FRecallRollbackController::Reset(uint32 Frame)
{
	FrameManager.Reset(Frame);
	ReplayEndFrame.Reset();
	ReplaySyncFrame = Frame;
}

void FRecallRollbackController::ReplayUntil(uint32 Frame)
{
	FrameManager.Reset(Frame);
	ReplayEndFrame = Frame;
	ReplaySyncFrame = Frame;
}

ERecallRollbackEvent FRecallRollbackController::OnFrameSync(IRecallRollbackSimulation& Simulation,
	const FRecallRollbackContext& Context)
{
	return IsReplaying()
		? SyncReplayedFrame(Simulation, Context.CurrentFrame)
		: SyncFrame(Simulation, Context);
}

ERecallRollbackEvent FRecallRollbackController::SyncFrame(IRecallRollbackSimulation& Simulation,
	const FRecallRollbackContext& Context)
{
	const uint32 Frame = Context.CurrentFrame;

	// We can't replay frames that we did not save, this happens when the rollback was paused
	const FRecallRollbackFrame* LastFrame = FrameManager.GetLastFrame();
	if (LastFrame && LastFrame->Comparator.Frame + 1 < Frame)
	{
		UE_LOG(LogRecallRollback, Warning, TEXT("%hs Frames are missing between %d and %d, unable to rollback before frame %d"),
			__FUNCTION__, LastFrame->Comparator.Frame, Frame, Frame);
		FrameManager.RemoveFrames();
	}

	const TOptional<FRecallRollbackRequest> Rollback = FrameManager.ProcessFrames(Context,
		[&](const FRecallRollbackFrame& SavedFrame) { return GetRollbackReason(Simulation, Context, SavedFrame); });

	// When it can't be restored, keep the frames so we can try again next frame
	if (!Rollback.IsSet() || !Simulation.ExecuteRollback(Rollback.GetValue(), Frame))
	{
		SaveFrame(Simulation, Frame);
		return ERecallRollbackEvent::None;
	}

	FrameManager.RemoveFramesAfter(Rollback->Snapshot->Frame);

	// The restored frame is about to be simulated again with the latest inputs
	FRecallRollbackFrame* RestoredFrame = FrameManager.GetLastFrame();
	RestoredFrame->Comparator = Simulation.CreateFrameComparator(RestoredFrame->Comparator.Frame);

	ReplayEndFrame = Frame;
	ReplaySyncFrame = Recall::Rollback::Utils::GetReplaySyncFrame(Context);

	return ERecallRollbackEvent::Begin;
}

ERecallRollbackEvent FRecallRollbackController::SyncReplayedFrame(IRecallRollbackSimulation& Simulation, uint32 Frame)
{
	// Confirmed frames are replayed with their final inputs, we will never need to restore the previous ones
	if (Frame >= ReplaySyncFrame)
	{
		SaveFrame(Simulation, Frame);
	}

	if (Frame < ReplayEndFrame.GetValue())
	{
		return ERecallRollbackEvent::None;
	}

	FrameManager.ForceSyncToFrame(ReplaySyncFrame);
	ReplayEndFrame.Reset();

	return ERecallRollbackEvent::End;
}

ERecallRollbackReason FRecallRollbackController::GetRollbackReason(IRecallRollbackSimulation& Simulation,
	const FRecallRollbackContext& Context, const FRecallRollbackFrame& Frame) const
{
	const FRecallSynchronizationFrameComparator LatestComparator = Simulation.CreateFrameComparator(Frame.Comparator.Frame);
	if (Frame.Comparator != LatestComparator)
	{
		UE_LOG(LogRecallRollback, Log, TEXT("DESYNC DETECTED at frame %d! Saved: %s, Current: %s"),
			Frame.Comparator.Frame, *Frame.Comparator.ToString(), *LatestComparator.ToString());
		return ERecallRollbackReason::Desync;
	}

	const bool bDebugRollback = Simulation.DebugShouldRollback()
		|| Recall::Rollback::Utils::ShouldForceRollback(Context, Frame.Comparator.Frame);
	return bDebugRollback ? ERecallRollbackReason::Debug : ERecallRollbackReason::None;
}

void FRecallRollbackController::SaveFrame(IRecallRollbackSimulation& Simulation, uint32 Frame)
{
	// We can't rollback before the last synced frame
	if (Frame < GetLastSyncedFrame())
	{
		return;
	}

	if (FrameManager.IsFull())
	{
		UE_LOG(LogRecallRollback, Error, TEXT("%hs Too many frames are waiting to be synced, unable to rollback before frame %d"),
			__FUNCTION__, Frame);
		FrameManager.RemoveFrames();
	}

	FRecallRollbackFrame& NewFrame = FrameManager.AddFrame(Simulation.CreateFrameComparator(Frame));
	Simulation.SaveSnapshot(*NewFrame.Snapshot);

	checkf(NewFrame.Snapshot->Frame == Frame,
		TEXT("%hs Comparator and snapshot should be on the same frame"), __FUNCTION__);
}
