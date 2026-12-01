// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "System/Synchronization/RecallRollbackController.h"
#include "Utility/Rollback/RecallRollbackUtils.h"

namespace RecallTestSuite::Rollback
{
	inline FRecallSynchronizationFrameComparator MakeComparator(uint32 Frame, uint16 InputCommand = 0)
	{
		FRecallPlayerInput PlayerInput;
		PlayerInput.PlayerId = TEXT("Player");
		PlayerInput.Input.InputCommand = InputCommand;

		FRecallSynchronizationFrameComparator Comparator;
		Comparator.Frame = Frame;
		Comparator.WorldComparators.AddDefaulted_GetRef().PlayerInputs.Add(PlayerInput);
		return Comparator;
	}

	/**
	 * Runs the real rollback controller with the same loop as URecallMultiSimSubsystem, without any world.
	 *
	 * The state of the simulation is a hash of every input played so far, so playing a wrong input or
	 * restoring a wrong frame ends up with a different state. The rules that should always be true are
	 * checked after every step, and added to Errors when they are not.
	 */
	struct FTestSimulation : public IRecallRollbackSimulation
	{
		// Settings
		int32 RollbackFrameCount = 8;
		int32 ForceRollbackFrameCount = 0;
		uint32 StepsPerTick = 1;
		bool bUseNetPause = false;
		bool bFailRollbacks = false;
		bool bPauseRollback = false;
		bool bAllowMissingSyncedFrame = false; // Set when frames are skipped on purpose

		/** Real input of a frame. */
		TFunction<uint16(uint32 /*Frame*/)> GetInput = [](uint32) { return uint16(0); };

		/** Last frame received at the start of a tick, everything is received by default like in single player. */
		TFunction<uint32(uint32 /*Tick*/)> GetReceivedFrame = [](uint32) { return MAX_uint32; };

		/** Called between the operations of the step thread, when the game thread could receive inputs. */
		TFunction<void()> OnInterleave = [] {};

		TFunction<bool()> ShouldRandomRollback = [] { return false; };

		// Results
		TArray<FRecallRollbackRequest> Rollbacks;
		TArray<uint32> ReplayedFrames;
		int32 FailedRollbackCount = 0;
		int32 NetPauseCount = 0;
		int32 SnapshotCount = 0;
		int32 ReplaySnapshotCount = 0;
		TArray<FString> Errors;

		FRecallRollbackController Controller;
		uint32 CurrentFrame = 0;
		uint32 ConfirmFrame = 0;

		/** Current frame at the start of each tick. */
		TArray<uint32> TickFrames;

		/**
		 * Frame received from a player that runs at the same speed as us, with a latency.
		 * Unlike a delay from the current frame, it catches up while we are net paused.
		 */
		uint32 GetFrameWithLatency(uint32 Latency) const
		{
			const uint32 LastTick = static_cast<uint32>(TickFrames.Num()) - 1;
			return Latency <= LastTick ? TickFrames[LastTick - Latency] : 0;
		}

		void Run(uint32 TickCount)
		{
			for (uint32 Index = 0; Index < TickCount; ++Index)
			{
				Tick();
			}
		}

		void Tick()
		{
			TickFrames.Add(CurrentFrame);

			// The confirm frame never goes backward or past the local simulation
			ConfirmFrame = FMath::Max(ConfirmFrame, FMath::Min(CurrentFrame, GetReceivedFrame(TickIndex++)));

			if (bUseNetPause && Recall::Rollback::Utils::ShouldNetPause(
				CurrentFrame, ConfirmFrame, Controller.GetLastSyncedFrame(), RollbackFrameCount))
			{
				++NetPauseCount;
				return;
			}

			// See URecallMultiSimSubsystem::GetMaxStepCount
			const int32 FramesAhead = static_cast<int32>(CurrentFrame - FMath::Min(CurrentFrame, ConfirmFrame));
			const int32 MaxStepCount = FMath::Max(0, FMath::Max(1, RollbackFrameCount) - FramesAhead) + 1;

			const uint32 TargetFrame = CurrentFrame + FMath::Min(StepsPerTick, static_cast<uint32>(MaxStepCount));
			PendingSteps = TargetFrame - CurrentFrame;
			while (PendingSteps > 0)
			{
				StepSimulation();
				--PendingSteps;
			}

			Verify(CurrentFrame == TargetFrame, TEXT("the rollback catches up with the current frame"));
			Verify(!Controller.IsReplaying(), TEXT("the replay ends before the end of the tick"));
		}

		/** Restarts from a frame, its state is considered synced like when loading a snapshot. */
		void LoadSnapshot(uint32 Frame)
		{
			CurrentFrame = Frame;
			ConfirmFrame = Frame;
			State = GetExpectedState(Frame);
			PreviousLastSyncedFrame = Frame;
			Controller.Reset(Frame);
		}

		/** Replays until a frame without any rollback, like when forcing the last synced frame. */
		void ReplayUntil(uint32 Frame)
		{
			PreviousLastSyncedFrame = Frame;
			Controller.ReplayUntil(Frame);
		}

		/** Simulates a frame, replayed ones included. See URecallMultiSimSubsystem::StepSimulation */
		void StepSimulation()
		{
			OnInterleave();

			if (!bPauseRollback || Controller.IsReplaying())
			{
				SyncFrame();
			}

			OnInterleave();

			State = HashCombineFast(State, static_cast<uint32>(GetKnownInput(CurrentFrame)));
			++CurrentFrame;
		}

		/** State before a frame is simulated, when every previous frame is simulated with its real inputs. */
		uint32 GetExpectedState(uint32 Frame)
		{
			while (static_cast<uint32>(ExpectedStates.Num()) <= Frame)
			{
				const uint32 PreviousFrame = static_cast<uint32>(ExpectedStates.Num()) - 1;
				ExpectedStates.Add(HashCombineFast(ExpectedStates.Last(), static_cast<uint32>(GetInput(PreviousFrame))));
			}
			return ExpectedStates[Frame];
		}

		// IRecallRollbackSimulation implementation Begin
		virtual FRecallSynchronizationFrameComparator CreateFrameComparator(uint32 Frame) const override
		{
			return MakeComparator(Frame, GetKnownInput(Frame));
		}

		virtual void SaveSnapshot(FRecallMultiSimSnapshot& OutSnapshot) override
		{
			++SnapshotCount;
			ReplaySnapshotCount += Controller.IsReplaying() ? 1 : 0;

			OutSnapshot.Frame = CurrentFrame;
			OutSnapshot.Time = static_cast<double>(State);
		}

		virtual bool ExecuteRollback(const FRecallRollbackRequest& Rollback, uint32 Frame) override
		{
			const FRecallMultiSimSnapshot& Snapshot = *Rollback.Snapshot;
			Verify(Frame == CurrentFrame, TEXT("the rollback is executed from the current frame"));
			Verify(Snapshot.Frame < Frame, TEXT("the restored frame is before the current one"));
			Verify(Snapshot.Frame > Controller.GetLastSyncedFrame(), TEXT("the restored frame is not synced yet"));
			Verify(Rollback.Reason != ERecallRollbackReason::None, TEXT("the rollback has a reason"));

			if (bFailRollbacks)
			{
				++FailedRollbackCount;
				return false;
			}

			Rollbacks.Add(Rollback);
			ReplayedFrames.Add(Frame - Snapshot.Frame);

			PendingSteps += Frame - Snapshot.Frame;
			CurrentFrame = Snapshot.Frame;
			State = static_cast<uint32>(Snapshot.Time);

			OnInterleave();
			return true;
		}

		virtual bool DebugShouldRollback() override { return ShouldRandomRollback(); }
		// IRecallRollbackSimulation implementation End

	private:
		TArray<uint32> ExpectedStates = { 0 };
		uint32 TickIndex = 0;
		uint32 PendingSteps = 0;
		uint32 State = 0;
		uint32 PreviousLastSyncedFrame = 0;

		/** Inputs past the confirm frame are predicted by repeating the last confirmed one. */
		uint16 GetKnownInput(uint32 Frame) const
		{
			return GetInput(FMath::Min(Frame, ConfirmFrame));
		}

		void Verify(bool bCondition, const TCHAR* Rule)
		{
			if (!bCondition)
			{
				Errors.Add(FString::Printf(TEXT("%s (CurrentFrame: %u, ConfirmFrame: %u, LastSyncedFrame: %u)"),
					Rule, CurrentFrame, ConfirmFrame, Controller.GetLastSyncedFrame()));
			}
		}

		void SyncFrame()
		{
			FRecallRollbackContext Context;
			Context.CurrentFrame = CurrentFrame;
			Context.ConfirmFrame = ConfirmFrame;
			Context.ForceRollbackFrameCount = ForceRollbackFrameCount;

			Controller.OnFrameSync(*this, Context);

			const uint32 LastSyncedFrame = Controller.GetLastSyncedFrame();
			Verify(LastSyncedFrame >= PreviousLastSyncedFrame, TEXT("the last synced frame never goes backward"));

			// Debug rollbacks also sync the predicted frames
			Verify(LastSyncedFrame <= FMath::Max(ConfirmFrame, PreviousLastSyncedFrame) || ForceRollbackFrameCount > 0,
				TEXT("only confirmed frames are synced"));
			PreviousLastSyncedFrame = LastSyncedFrame;

			if (Controller.IsReplaying() || LastSyncedFrame > CurrentFrame)
			{
				return;
			}

			if (ForceRollbackFrameCount == 0 || LastSyncedFrame <= ConfirmFrame)
			{
				const FRecallRollbackFrame* SyncedFrame = Controller.FindLastSyncedFrame();
				if (SyncedFrame)
				{
					Verify(SyncedFrame->Snapshot->Frame == LastSyncedFrame, TEXT("the last synced snapshot is on the right frame"));
					Verify(static_cast<uint32>(SyncedFrame->Snapshot->Time) == GetExpectedState(LastSyncedFrame),
						TEXT("the last synced state only comes from the real inputs"));
				}
				else
				{
					Verify(bPauseRollback || bAllowMissingSyncedFrame, TEXT("the last synced frame is saved"));
				}
			}
		}
	};
}
