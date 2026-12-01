// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "System/Synchronization/RecallRollbackFrameManager.h"

/**
 * What the rollback controller needs from the simulation.
 */
class RECALLONLINE_API IRecallRollbackSimulation
{
public:
	virtual ~IRecallRollbackSimulation() = default;

	/** Creates the comparator of a frame from its latest known inputs. */
	virtual FRecallSynchronizationFrameComparator CreateFrameComparator(uint32 Frame) const = 0;

	/** Saves the current state of the simulation, before the current frame is simulated. */
	virtual void SaveSnapshot(FRecallMultiSimSnapshot& OutSnapshot) = 0;

	/**
	 * Restores a snapshot, then requests the simulation to catch up until the current frame.
	 * Returns false if the snapshot can't be restored, the simulation should be left unchanged.
	 */
	virtual bool ExecuteRollback(const FRecallRollbackRequest& Rollback, uint32 CurrentFrame) = 0;

	/** Debug only, triggers a rollback even if the frame is synced. */
	virtual bool DebugShouldRollback() { return false; }
};

/** What happened during a frame sync. */
enum class ERecallRollbackEvent : uint8
{
	None,
	Begin,	// A snapshot was restored, the next frames are replayed
	End		// The replay caught up with the frame that triggered the rollback
};

/**
 * Synchronizes the frames of a simulation, by rolling back the ones that were simulated with wrong inputs.
 *
 * OnFrameSync must be called before simulating each frame, replayed ones included:
 *  - Normal frame: check the confirmed frames. If one is out of sync, restore it and begin to replay.
 *    Otherwise, save the current frame.
 *  - Replayed frame: save the frames that are not confirmed yet, they may have to be restored later.
 *    Once the replay is done, every confirmed frame is synced as it was replayed with its final inputs.
 *
 * It does not depend on any world, so each scenario can be tested in isolation.
 */
class RECALLONLINE_API FRecallRollbackController
{
public:
	uint32 GetLastSyncedFrame() const { return FrameManager.GetLastSyncedFrame(); }
	bool IsReplaying() const { return ReplayEndFrame.IsSet(); }

	/** Finds the last synced frame to share its snapshot, can be null when it was not saved. */
	const FRecallRollbackFrame* FindLastSyncedFrame() const { return FrameManager.FindFrame(GetLastSyncedFrame()); }

	const FRecallRollbackFrameManager& GetFrameManager() const { return FrameManager; }

	/** Restarts from a synced frame, stops any replay. */
	void Reset(uint32 Frame);

	/** Considers every frame until this one as synced, and handles them as a replay. */
	void ReplayUntil(uint32 Frame);

	ERecallRollbackEvent OnFrameSync(IRecallRollbackSimulation& Simulation, const FRecallRollbackContext& Context);

private:
	FRecallRollbackFrameManager FrameManager;

	// Last frame to replay, only set during a replay
	TOptional<uint32> ReplayEndFrame;

	// Frame to sync at the end of the replay, the previous ones do not need to be saved.
	// Set when the replay begins, because the confirm frame can change until it ends
	uint32 ReplaySyncFrame = 0;

	ERecallRollbackEvent SyncFrame(IRecallRollbackSimulation& Simulation, const FRecallRollbackContext& Context);
	ERecallRollbackEvent SyncReplayedFrame(IRecallRollbackSimulation& Simulation, uint32 Frame);

	ERecallRollbackReason GetRollbackReason(IRecallRollbackSimulation& Simulation,
		const FRecallRollbackContext& Context, const FRecallRollbackFrame& Frame) const;

	void SaveFrame(IRecallRollbackSimulation& Simulation, uint32 Frame);
};
