// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "CoreMinimal.h"
#include "HAL/IConsoleManager.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "RecallTestRollbackSimulation.h"

#if WITH_DEV_AUTOMATION_TESTS

#define RECALL_ROLLBACK_TEST(TestClass, TestName) \
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(TestClass, "Recall.Rollback." TestName, \
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

namespace RecallTestSuite::Rollback
{
	/** Remote inputs are received a fixed number of ticks later. */
	TFunction<uint32(uint32)> MakeDelay(uint32 Delay)
	{
		return [Delay](uint32 Tick) { return Tick - FMath::Min(Tick, Delay); };
	}

	/** The input changes once, from 0 to 1. */
	TFunction<uint16(uint32)> MakeInputChange(uint32 ChangeFrame)
	{
		return [ChangeFrame](uint32 Frame) { return static_cast<uint16>(Frame >= ChangeFrame ? 1 : 0); };
	}

	uint32 GetMaxReplayedFrames(const FTestSimulation& Simulation)
	{
		uint32 MaxReplayedFrames = 0;
		for (const uint32 ReplayedFrames : Simulation.ReplayedFrames)
		{
			MaxReplayedFrames = FMath::Max(MaxReplayedFrames, ReplayedFrames);
		}
		return MaxReplayedFrames;
	}

	/** Checks the rules that should be true for every simulation. */
	void TestSimulation(FAutomationTestBase& Test, const FString& Name, const FTestSimulation& Simulation)
	{
		if (!Simulation.Errors.IsEmpty())
		{
			Test.AddError(FString::Printf(TEXT("%s: %d broken rules, first one: %s"),
				*Name, Simulation.Errors.Num(), *Simulation.Errors[0]));
		}

		// See Recall::Simulation::Utils::GetMaxStepCount
		Test.TestTrue(Name + TEXT(": the replay stays within the maximum step count"),
			GetMaxReplayedFrames(Simulation) <= static_cast<uint32>(FMath::Max(2, Simulation.RollbackFrameCount + 1)));
	}

	void AddFrame(FRecallRollbackFrameManager& FrameManager, uint32 Frame, uint16 InputCommand = 0)
	{
		FrameManager.AddFrame(MakeComparator(Frame, InputCommand)).Snapshot->Frame = Frame;
	}

	FRecallRollbackContext MakeContext(uint32 CurrentFrame, uint32 ConfirmFrame, int32 ForceRollbackFrameCount = 0)
	{
		FRecallRollbackContext Context;
		Context.CurrentFrame = CurrentFrame;
		Context.ConfirmFrame = ConfirmFrame;
		Context.ForceRollbackFrameCount = ForceRollbackFrameCount;
		return Context;
	}

	/** The real inputs are always 0. */
	ERecallRollbackReason GetReason(const FRecallRollbackFrame& Frame)
	{
		return Frame.Comparator == MakeComparator(Frame.Comparator.Frame)
			? ERecallRollbackReason::None
			: ERecallRollbackReason::Desync;
	}
}

/**
 * Scenarios that should not rollback
 */

// In single player every frame is confirmed and nothing can be out of sync, whatever the rollback frame count is.
RECALL_ROLLBACK_TEST(FRecallRollbackStandaloneTest, "NoRollback.Standalone")
bool FRecallRollbackStandaloneTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	for (const int32 RollbackFrameCount : { 1, 2, 3, 8, 16 })
	{
		// The confirm frame is only updated once per tick, while a tick can step multiple frames
		for (uint32 StepsPerTick = 1; StepsPerTick <= static_cast<uint32>(RollbackFrameCount) + 1; ++StepsPerTick)
		{
			FTestSimulation Simulation;
			Simulation.RollbackFrameCount = RollbackFrameCount;
			Simulation.StepsPerTick = StepsPerTick;
			Simulation.bUseNetPause = true;
			Simulation.Run(300);

			const FString Name = FString::Printf(TEXT("RollbackFrameCount %d, %u steps"), RollbackFrameCount, StepsPerTick);
			TestEqual(Name + TEXT(": rollbacks"), Simulation.Rollbacks.Num(), 0);
			TestEqual(Name + TEXT(": net pauses"), Simulation.NetPauseCount, 0);
			TestEqual(Name + TEXT(": frames"), Simulation.CurrentFrame, 300u * StepsPerTick);
			TestSimulation(*this, Name, Simulation);
		}
	}

	// Our own inputs change all the time, but are known before the frame is simulated
	FTestSimulation Simulation;
	Simulation.RollbackFrameCount = 2;
	Simulation.GetInput = [](uint32 Frame) { return static_cast<uint16>(Frame); };
	Simulation.Run(300);
	TestEqual(TEXT("Changing inputs: rollbacks"), Simulation.Rollbacks.Num(), 0);
	TestEqual(TEXT("Changing inputs: last synced frame"), Simulation.Controller.GetLastSyncedFrame(), 298u);
	TestSimulation(*this, TEXT("Changing inputs"), Simulation);

	return true;
}

RECALL_ROLLBACK_TEST(FRecallRollbackCorrectPredictionTest, "NoRollback.CorrectPrediction")
bool FRecallRollbackCorrectPredictionTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	for (const int32 RollbackFrameCount : { 2, 3, 8, 16 })
	{
		for (uint32 Delay = 0; Delay < static_cast<uint32>(RollbackFrameCount); ++Delay)
		{
			FTestSimulation Simulation;
			Simulation.RollbackFrameCount = RollbackFrameCount;
			Simulation.GetReceivedFrame = MakeDelay(Delay);
			Simulation.Run(300);

			const FString Name = FString::Printf(TEXT("RollbackFrameCount %d, delay %u"), RollbackFrameCount, Delay);
			TestEqual(Name + TEXT(": rollbacks"), Simulation.Rollbacks.Num(), 0);
			TestEqual(Name + TEXT(": last synced frame"), Simulation.Controller.GetLastSyncedFrame(),
				FMath::Min(298u, 299u - Delay));
			TestSimulation(*this, Name, Simulation);
		}
	}

	return true;
}

// A wrong prediction can't be detected until its frame is confirmed.
RECALL_ROLLBACK_TEST(FRecallRollbackUnconfirmedTest, "NoRollback.UnconfirmedFrame")
bool FRecallRollbackUnconfirmedTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	uint32 ReceivedFrame = 9;
	FTestSimulation Simulation;
	Simulation.GetInput = MakeInputChange(10);
	Simulation.GetReceivedFrame = [&ReceivedFrame](uint32) { return ReceivedFrame; };
	Simulation.Run(15);
	TestEqual(TEXT("No rollback before the frame is confirmed"), Simulation.Rollbacks.Num(), 0);
	TestEqual(TEXT("Synced until the confirm frame"), Simulation.Controller.GetLastSyncedFrame(), 9u);

	ReceivedFrame = 10;
	Simulation.Run(1);
	TestEqual(TEXT("Rollback once confirmed"), Simulation.Rollbacks.Num(), 1);
	TestEqual(TEXT("Synced until the new confirm frame"), Simulation.Controller.GetLastSyncedFrame(), 10u);
	TestSimulation(*this, TEXT("Unconfirmed"), Simulation);

	return true;
}

/**
 * Scenarios that should rollback
 */

// A single wrong prediction is fixed by a single rollback, to the first frame that was wrong.
RECALL_ROLLBACK_TEST(FRecallRollbackSingleTest, "Rollback.SingleWrongPrediction")
bool FRecallRollbackSingleTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	constexpr uint32 ChangeFrame = 50;

	for (const int32 RollbackFrameCount : { 2, 3, 8, 16 })
	{
		for (uint32 Delay = 1; Delay < static_cast<uint32>(RollbackFrameCount); ++Delay)
		{
			FTestSimulation Simulation;
			Simulation.RollbackFrameCount = RollbackFrameCount;
			Simulation.GetReceivedFrame = MakeDelay(Delay);
			Simulation.GetInput = MakeInputChange(ChangeFrame);
			Simulation.Run(300);

			const FString Name = FString::Printf(TEXT("RollbackFrameCount %d, delay %u"), RollbackFrameCount, Delay);
			if (TestEqual(Name + TEXT(": rollbacks"), Simulation.Rollbacks.Num(), 1))
			{
				TestTrue(Name + TEXT(": reason"), Simulation.Rollbacks[0].Reason == ERecallRollbackReason::Desync);
				TestEqual(Name + TEXT(": replayed frames"), Simulation.ReplayedFrames[0], Delay);
				TestEqual(Name + TEXT(": snapshots during the replay"), Simulation.ReplaySnapshotCount, static_cast<int32>(Delay));
			}
			TestSimulation(*this, Name, Simulation);
		}
	}

	return true;
}

// Each wrong prediction triggers its own rollback, without any additional one.
RECALL_ROLLBACK_TEST(FRecallRollbackRepeatedTest, "Rollback.RepeatedWrongPredictions")
bool FRecallRollbackRepeatedTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	constexpr uint32 FrameCount = 300;

	for (const int32 RollbackFrameCount : { 2, 3, 8 })
	{
		for (uint32 Delay = 1; Delay < static_cast<uint32>(RollbackFrameCount); ++Delay)
		{
			for (const uint32 InputFrameCount : { 1u, 2u, 5u, 13u, 150u })
			{
				FTestSimulation Simulation;
				Simulation.RollbackFrameCount = RollbackFrameCount;
				Simulation.GetReceivedFrame = MakeDelay(Delay);
				Simulation.GetInput = [InputFrameCount](uint32 Frame) { return static_cast<uint16>(Frame / InputFrameCount); };
				Simulation.Run(FrameCount);

				const FString Name = FString::Printf(TEXT("RollbackFrameCount %d, delay %u, new input every %u frames"),
					RollbackFrameCount, Delay, InputFrameCount);
				const uint32 LastConfirmFrame = FrameCount - 1 - Delay;
				TestEqual(Name + TEXT(": rollbacks"), Simulation.Rollbacks.Num(), static_cast<int32>(LastConfirmFrame / InputFrameCount));
				TestSimulation(*this, Name, Simulation);

				uint32 TotalReplayedFrames = 0;
				for (const uint32 ReplayedFrames : Simulation.ReplayedFrames)
				{
					TotalReplayedFrames += ReplayedFrames;
				}
				AddInfo(FString::Printf(TEXT("%s: %d rollbacks, %u replayed frames, %d snapshots (%d during replays)"),
					*Name, Simulation.Rollbacks.Num(), TotalReplayedFrames, Simulation.SnapshotCount, Simulation.ReplaySnapshotCount));
			}
		}
	}

	return true;
}

// Many frames are confirmed at once: wherever the wrong one is, it should be the one restored.
RECALL_ROLLBACK_TEST(FRecallRollbackBurstTest, "Rollback.ConfirmedBurst")
bool FRecallRollbackBurstTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	// Nothing is received between frames 10 and 16
	for (uint32 ChangeFrame = 11; ChangeFrame <= 17; ++ChangeFrame)
	{
		FTestSimulation Simulation;
		Simulation.GetInput = MakeInputChange(ChangeFrame);
		Simulation.GetReceivedFrame = [](uint32 Tick) { return Tick > 10 && Tick < 17 ? 10u : Tick; };
		Simulation.Run(40);

		const FString Name = FString::Printf(TEXT("Wrong frame %u"), ChangeFrame);

		// Frame 17 is confirmed before being simulated
		const bool bExpectRollback = ChangeFrame < 17;
		TestEqual(Name + TEXT(": rollbacks"), Simulation.Rollbacks.Num(), bExpectRollback ? 1 : 0);
		if (bExpectRollback && !Simulation.ReplayedFrames.IsEmpty())
		{
			TestEqual(Name + TEXT(": replayed frames"), Simulation.ReplayedFrames[0], 17u - ChangeFrame);
		}
		TestSimulation(*this, Name, Simulation);
	}

	return true;
}

// Inputs are received by the game thread while the step thread is running.
RECALL_ROLLBACK_TEST(FRecallRollbackInputRaceTest, "Rollback.InputReceivedDuringStep")
bool FRecallRollbackInputRaceTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	// Frame 11 is saved with the prediction 0, then simulated with the prediction 1, and its real input is 0.
	// Comparing frame 11 is not enough to detect it. But a prediction only changes when a previous one was also
	// wrong, here for frame 10, so restoring it fixes both.
	{
		uint32 ReceivedFrame = 9;
		int32 InterleaveIndex = 0;
		FTestSimulation Simulation;
		Simulation.GetInput = [](uint32 Frame) { return static_cast<uint16>(Frame == 10 ? 1 : 0); };
		Simulation.GetReceivedFrame = [&ReceivedFrame](uint32) { return ReceivedFrame; };
		Simulation.OnInterleave = [&]
		{
			// After the sync of frame 11, before it is simulated
			if (Simulation.CurrentFrame == 11 && ++InterleaveIndex == 2)
			{
				Simulation.ConfirmFrame = 10;
			}
		};
		Simulation.Run(12);
		Simulation.OnInterleave = [] {};

		ReceivedFrame = MAX_uint32;
		Simulation.Run(10);
		TestEqual(TEXT("Received before simulating: rollbacks"), Simulation.Rollbacks.Num(), 1);
		TestEqual(TEXT("Received before simulating: replayed frames"), GetMaxReplayedFrames(Simulation), 2u);
		TestSimulation(*this, TEXT("Received before simulating"), Simulation);
	}

	// Frames are confirmed during a replay
	for (const uint32 ChangeFrame : { 11u, 12u, 13u, 14u })
	{
		uint32 ReceivedFrame = 9;
		FTestSimulation Simulation;
		Simulation.GetInput = [ChangeFrame](uint32 Frame)
		{
			return static_cast<uint16>(Frame < 10 ? 0 : Frame < ChangeFrame ? 1 : 2);
		};
		Simulation.GetReceivedFrame = [&ReceivedFrame](uint32) { return ReceivedFrame; };
		Simulation.Run(15);

		ReceivedFrame = 10;
		Simulation.OnInterleave = [&]
		{
			if (Simulation.Controller.IsReplaying())
			{
				Simulation.ConfirmFrame = FMath::Max(Simulation.ConfirmFrame, 14u);
			}
		};
		Simulation.Run(1);
		ReceivedFrame = MAX_uint32;
		Simulation.Run(10);

		const FString Name = FString::Printf(TEXT("Frame %u confirmed during a replay"), ChangeFrame);
		TestTrue(Name + TEXT(": rollbacks"), Simulation.Rollbacks.Num() >= 1);
		TestSimulation(*this, Name, Simulation);
	}

	return true;
}

// The simulation should keep going with any connection, and always end up with the right state.
RECALL_ROLLBACK_TEST(FRecallRollbackRandomTest, "Rollback.RandomConditions")
bool FRecallRollbackRandomTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	int32 TotalRollbacks = 0;
	int32 TotalNetPauses = 0;

	for (int32 Seed = 0; Seed < 500; ++Seed)
	{
		FRandomStream Random(Seed);
		FRandomStream InputRandom(Seed);
		TArray<uint16> Inputs;

		// Few different values, so the inputs often go back to a previous one
		const float InputChangeChance = InputRandom.FRandRange(0.01f, 1.0f);

		FTestSimulation Simulation;
		Simulation.bUseNetPause = true;
		Simulation.RollbackFrameCount = Random.RandRange(1, 16);
		Simulation.StepsPerTick = static_cast<uint32>(Random.RandRange(1, 4));
		Simulation.GetInput = [&](uint32 Frame)
		{
			while (static_cast<uint32>(Inputs.Num()) <= Frame)
			{
				const bool bChange = Inputs.IsEmpty() || InputRandom.FRand() < InputChangeChance;
				Inputs.Add(bChange ? static_cast<uint16>(InputRandom.RandRange(0, 2)) : Inputs.Last());
			}
			return Inputs[Frame];
		};

		// Random delay, with some stalls
		const int32 MaxDelay = Random.RandRange(0, 12);
		const float StallChance = Random.FRandRange(0.0f, 0.1f);
		int32 StallTicks = 0;
		Simulation.GetReceivedFrame = [&](uint32)
		{
			if (StallTicks == 0 && Random.FRand() < StallChance)
			{
				StallTicks = Random.RandRange(1, 30);
			}
			if (StallTicks > 0)
			{
				--StallTicks;
				return 0u;
			}
			return Simulation.GetFrameWithLatency(static_cast<uint32>(Random.RandRange(0, MaxDelay)));
		};

		const float InterleaveChance = Random.FRandRange(0.0f, 0.2f);
		Simulation.OnInterleave = [&]
		{
			if (Simulation.ConfirmFrame < Simulation.CurrentFrame && Random.FRand() < InterleaveChance)
			{
				++Simulation.ConfirmFrame;
			}
		};

		Simulation.Run(1000);

		// Receive everything
		Simulation.GetReceivedFrame = [](uint32) { return MAX_uint32; };
		Simulation.OnInterleave = [] {};
		Simulation.StepsPerTick = 1;
		const uint32 RecoverFrame = Simulation.CurrentFrame;
		Simulation.Run(10);

		const FString Name = FString::Printf(TEXT("Seed %d (RollbackFrameCount %d, max delay %d, frame %u)"),
			Seed, Simulation.RollbackFrameCount, MaxDelay, Simulation.CurrentFrame);
		TestTrue(Name + TEXT(": the simulation keeps going"), RecoverFrame > 50);
		TestEqual(Name + TEXT(": back to full speed"), Simulation.CurrentFrame, RecoverFrame + 10);
		TestEqual(Name + TEXT(": every previous frame is synced"),
			Simulation.Controller.GetLastSyncedFrame(), Simulation.CurrentFrame - 2);
		TestSimulation(*this, Name, Simulation);

		TotalRollbacks += Simulation.Rollbacks.Num();
		TotalNetPauses += Simulation.NetPauseCount;
	}

	TestTrue(TEXT("Covers rollbacks"), TotalRollbacks > 0);
	TestTrue(TEXT("Covers net pauses"), TotalNetPauses > 0);
	AddInfo(FString::Printf(TEXT("%d rollbacks, %d net pauses"), TotalRollbacks, TotalNetPauses));

	return true;
}

/**
 * Net pause
 */

RECALL_ROLLBACK_TEST(FRecallRollbackNetPauseRuleTest, "NetPause.Rule")
bool FRecallRollbackNetPauseRuleTest::RunTest(const FString& Parameters)
{
	using Recall::Rollback::Utils::ShouldNetPause;

	TestFalse(TEXT("Rollback disabled"), ShouldNetPause(100, 10, 10, 0));
	TestFalse(TEXT("Current frame is confirmed"), ShouldNetPause(10, 10, 10, 1));
	TestFalse(TEXT("Current frame is before the confirm frame"), ShouldNetPause(9, 10, 5, 1));

	TestFalse(TEXT("Below the limit"), ShouldNetPause(17, 10, 10, 8));
	TestTrue(TEXT("Past the limit"), ShouldNetPause(18, 10, 10, 8));

	TestFalse(TEXT("Below the limit with 1 frame to sync"), ShouldNetPause(16, 10, 9, 8));
	TestTrue(TEXT("Past the limit with 1 frame to sync"), ShouldNetPause(17, 10, 9, 8));

	TestFalse(TEXT("Below the limit with many frames to sync"), ShouldNetPause(15, 10, 0, 8));
	TestTrue(TEXT("Past the limit with many frames to sync"), ShouldNetPause(16, 10, 0, 8));

	return true;
}

// The simulation waits for the other players when nothing is received, then starts again.
RECALL_ROLLBACK_TEST(FRecallRollbackNetPauseStallTest, "NetPause.StallAndRecover")
bool FRecallRollbackNetPauseStallTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	for (const int32 RollbackFrameCount : { 1, 2, 3, 8, 16 })
	{
		bool bStalled = false;
		FTestSimulation Simulation;
		Simulation.bUseNetPause = true;
		Simulation.RollbackFrameCount = RollbackFrameCount;
		Simulation.GetInput = MakeInputChange(51);
		Simulation.GetReceivedFrame = [&bStalled](uint32) { return bStalled ? 0 : MAX_uint32; };
		Simulation.Run(50);

		const FString Name = FString::Printf(TEXT("RollbackFrameCount %d"), RollbackFrameCount);

		bStalled = true;
		Simulation.Run(100);
		const uint32 StalledFrame = Simulation.CurrentFrame;
		TestTrue(Name + TEXT(": net paused"), Simulation.NetPauseCount > 0);
		TestTrue(Name + TEXT(": does not run too far ahead"),
			StalledFrame <= Simulation.ConfirmFrame + static_cast<uint32>(RollbackFrameCount));

		bStalled = false;
		Simulation.Run(50);
		TestEqual(Name + TEXT(": starts again"), Simulation.CurrentFrame, StalledFrame + 50);
		TestSimulation(*this, Name, Simulation);
	}

	return true;
}

// Speed of the simulation with a constant latency, logged to help picking a rollback frame count.
RECALL_ROLLBACK_TEST(FRecallRollbackNetPauseLatencyTest, "NetPause.Latency")
bool FRecallRollbackNetPauseLatencyTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	constexpr uint32 TickCount = 600;

	for (const int32 RollbackFrameCount : { 1, 2, 3, 4, 8 })
	{
		for (uint32 Latency = 0; Latency <= static_cast<uint32>(RollbackFrameCount); ++Latency)
		{
			FTestSimulation Simulation;
			Simulation.bUseNetPause = true;
			Simulation.RollbackFrameCount = RollbackFrameCount;
			Simulation.GetReceivedFrame = [&Simulation, Latency](uint32) { return Simulation.GetFrameWithLatency(Latency); };
			Simulation.Run(TickCount);

			const FString Name = FString::Printf(TEXT("RollbackFrameCount %d, latency %u"), RollbackFrameCount, Latency);
			AddInfo(FString::Printf(TEXT("%s: %u frames and %d net pauses in %u ticks"),
				*Name, Simulation.CurrentFrame, Simulation.NetPauseCount, TickCount));

			TestEqual(Name + TEXT(": rollbacks"), Simulation.Rollbacks.Num(), 0);
			TestTrue(Name + TEXT(": the simulation keeps going"), Simulation.CurrentFrame >= TickCount / (Latency + 1));
			if (Latency == 0)
			{
				TestEqual(Name + TEXT(": no net pause"), Simulation.NetPauseCount, 0);
			}
			TestSimulation(*this, Name, Simulation);
		}
	}

	return true;
}

/**
 * Pause, reset and errors
 */

RECALL_ROLLBACK_TEST(FRecallRollbackPauseTest, "Controller.PauseRollback")
bool FRecallRollbackPauseTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	AddExpectedMessage(TEXT("Frames are missing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FTestSimulation Simulation;
	Simulation.GetInput = MakeInputChange(30);
	Simulation.GetReceivedFrame = MakeDelay(3);
	Simulation.bAllowMissingSyncedFrame = true;
	Simulation.Run(20);
	const uint32 LastSyncedFrame = Simulation.Controller.GetLastSyncedFrame();

	// The frames are not saved anymore, so the wrong predictions can't be fixed
	Simulation.bPauseRollback = true;
	Simulation.Run(5);
	TestEqual(TEXT("Nothing is synced while paused"), Simulation.Controller.GetLastSyncedFrame(), LastSyncedFrame);

	// The first saved frame is not confirmed yet, it should not be synced
	Simulation.bPauseRollback = false;
	Simulation.Run(2);
	TestEqual(TEXT("Unconfirmed frames are not synced after the pause"), Simulation.Controller.GetLastSyncedFrame(), LastSyncedFrame);

	Simulation.Run(50);
	TestEqual(TEXT("Rollback works again"), Simulation.Rollbacks.Num(), 1);
	TestEqual(TEXT("Synced again"), Simulation.Controller.GetLastSyncedFrame(), Simulation.ConfirmFrame);
	TestSimulation(*this, TEXT("Pause"), Simulation);

	return true;
}

RECALL_ROLLBACK_TEST(FRecallRollbackResetTest, "Controller.Reset")
bool FRecallRollbackResetTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	// Load a snapshot in the past, in the future, and from the start
	for (const uint32 ResetFrame : { 10u, 100u, 0u })
	{
		const FString Name = FString::Printf(TEXT("Reset to %u"), ResetFrame);

		FTestSimulation Simulation;
		Simulation.GetInput = [](uint32 Frame) { return static_cast<uint16>(Frame / 5); };
		Simulation.GetReceivedFrame = [&Simulation](uint32) { return Simulation.CurrentFrame - FMath::Min(Simulation.CurrentFrame, 3u); };
		Simulation.Run(50);

		Simulation.LoadSnapshot(ResetFrame);
		TestEqual(Name + TEXT(": last synced frame"), Simulation.Controller.GetLastSyncedFrame(), ResetFrame);
		TestTrue(Name + TEXT(": no more frames"), Simulation.Controller.GetFrameManager().GetFrameBuffer().IsEmpty());
		TestNull(Name + TEXT(": no snapshot to share"), Simulation.Controller.FindLastSyncedFrame());

		Simulation.Run(1);
		TestNotNull(Name + TEXT(": the first frame can be shared"), Simulation.Controller.FindLastSyncedFrame());

		Simulation.Run(50);
		TestEqual(Name + TEXT(": syncs again"), Simulation.Controller.GetLastSyncedFrame(), Simulation.ConfirmFrame);
		TestSimulation(*this, Name, Simulation);
	}

	// Stop a replay
	FTestSimulation Simulation;
	Simulation.ReplayUntil(10);
	TestTrue(TEXT("Replaying"), Simulation.Controller.IsReplaying());
	Simulation.LoadSnapshot(5);
	TestFalse(TEXT("Not replaying after a reset"), Simulation.Controller.IsReplaying());
	Simulation.Run(10);
	TestSimulation(*this, TEXT("Reset during a replay"), Simulation);

	return true;
}

RECALL_ROLLBACK_TEST(FRecallRollbackReplayUntilTest, "Controller.ReplayUntil")
bool FRecallRollbackReplayUntilTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	// Forward: nothing is saved before the target, which is already synced
	{
		FTestSimulation Simulation;
		Simulation.Run(20);
		const int32 SnapshotCount = Simulation.SnapshotCount;

		Simulation.ReplayUntil(30);
		while (Simulation.CurrentFrame < 30)
		{
			Simulation.StepSimulation();
			TestTrue(TEXT("Forward: replaying"), Simulation.Controller.IsReplaying());
		}
		TestEqual(TEXT("Forward: nothing saved before the target"), Simulation.SnapshotCount, SnapshotCount);

		Simulation.StepSimulation();
		TestFalse(TEXT("Forward: replay ended"), Simulation.Controller.IsReplaying());
		TestEqual(TEXT("Forward: last synced frame"), Simulation.Controller.GetLastSyncedFrame(), 30u);
		TestNotNull(TEXT("Forward: the target is saved"), Simulation.Controller.FindLastSyncedFrame());

		Simulation.Run(10);
		TestEqual(TEXT("Forward: no rollback"), Simulation.Rollbacks.Num(), 0);
		TestSimulation(*this, TEXT("Forward"), Simulation);
	}

	// Frame 0 is a valid target, and a target in the past should not replay forever
	for (const uint32 StartFrame : { 0u, 20u })
	{
		const FString Name = FString::Printf(TEXT("Until frame 0 from %u"), StartFrame);

		FTestSimulation Simulation;
		Simulation.bAllowMissingSyncedFrame = true;
		Simulation.Run(StartFrame);
		Simulation.ReplayUntil(0);
		TestTrue(Name + TEXT(": replaying"), Simulation.Controller.IsReplaying());

		Simulation.Run(1);
		TestFalse(Name + TEXT(": replay ended"), Simulation.Controller.IsReplaying());

		Simulation.Run(10);
		TestEqual(Name + TEXT(": syncs again"), Simulation.Controller.GetLastSyncedFrame(), Simulation.CurrentFrame - 2);
		TestSimulation(*this, Name, Simulation);
	}

	return true;
}

// The simulation did not change when a snapshot can't be restored, so nothing should be replayed.
RECALL_ROLLBACK_TEST(FRecallRollbackFailedTest, "Controller.FailedRollback")
bool FRecallRollbackFailedTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	FTestSimulation Simulation;
	Simulation.GetInput = MakeInputChange(20);
	Simulation.GetReceivedFrame = MakeDelay(2);
	Simulation.bFailRollbacks = true;
	Simulation.Run(25);
	TestEqual(TEXT("Retries every frame"), Simulation.FailedRollbackCount, 3);
	TestEqual(TEXT("Out of sync frames are not synced"), Simulation.Controller.GetLastSyncedFrame(), 19u);

	Simulation.bFailRollbacks = false;
	Simulation.Run(10);
	TestEqual(TEXT("Fixed by the next rollback"), Simulation.Rollbacks.Num(), 1);
	TestEqual(TEXT("Synced again"), Simulation.Controller.GetLastSyncedFrame(), Simulation.ConfirmFrame);
	TestSimulation(*this, TEXT("Failed rollback"), Simulation);

	return true;
}

// Nothing is confirmed for longer than what we can save.
RECALL_ROLLBACK_TEST(FRecallRollbackFullBufferTest, "Controller.FullBuffer")
bool FRecallRollbackFullBufferTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	AddExpectedError(TEXT("Too many frames are waiting"), EAutomationExpectedErrorFlags::Contains, 1);

	bool bStalled = true;
	FTestSimulation Simulation;
	Simulation.bAllowMissingSyncedFrame = true;
	Simulation.GetReceivedFrame = [&bStalled](uint32) { return bStalled ? 0 : MAX_uint32; };
	Simulation.Run(RECALL_ROLLBACK_FRAME_BUFFER);
	TestEqual(TEXT("The buffer is full"), Simulation.Controller.GetFrameManager().GetFrameBuffer().Num(), RECALL_ROLLBACK_FRAME_BUFFER);

	Simulation.Run(1);
	TestEqual(TEXT("Only the new frame is kept"), Simulation.Controller.GetFrameManager().GetFrameBuffer().Num(), 1);
	TestEqual(TEXT("It is not synced"), Simulation.Controller.GetLastSyncedFrame(), 0u);

	bStalled = false;
	Simulation.Run(10);
	TestEqual(TEXT("Syncs again"), Simulation.Controller.GetLastSyncedFrame(), Simulation.CurrentFrame - 2);
	TestSimulation(*this, TEXT("Full buffer"), Simulation);

	return true;
}

/**
 * Debug rollbacks
 */

RECALL_ROLLBACK_TEST(FRecallRollbackForcedTest, "Debug.ForcedRollback")
bool FRecallRollbackForcedTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	constexpr uint32 FrameCount = 100;

	for (const uint32 Delay : { 0u, 2u })
	{
		for (const int32 ForceRollbackFrameCount : { 1, 2, 5, 8 })
		{
			FTestSimulation Simulation;
			Simulation.ForceRollbackFrameCount = ForceRollbackFrameCount;
			Simulation.GetReceivedFrame = MakeDelay(Delay);
			Simulation.Run(FrameCount);

			// Frame 0 is already synced, so there is nothing to rollback before frame 2
			const FString Name = FString::Printf(TEXT("Delay %u, force %d frames"), Delay, ForceRollbackFrameCount);
			TestEqual(Name + TEXT(": rollback every frame"), Simulation.Rollbacks.Num(), static_cast<int32>(FrameCount) - 2);

			for (int32 Index = 0; Index < Simulation.Rollbacks.Num(); ++Index)
			{
				const bool bIsExpected = Simulation.Rollbacks[Index].Reason == ERecallRollbackReason::Debug
					&& Simulation.ReplayedFrames[Index] == static_cast<uint32>(FMath::Min(Index + 1, ForceRollbackFrameCount));
				if (!bIsExpected)
				{
					AddError(FString::Printf(TEXT("%s: rollback %d replayed %u frames (%s)"), *Name, Index,
						Simulation.ReplayedFrames[Index], LexToString(Simulation.Rollbacks[Index].Reason)));
					break;
				}
			}
			TestSimulation(*this, Name, Simulation);
		}
	}

	return true;
}

RECALL_ROLLBACK_TEST(FRecallRollbackRandomDebugTest, "Debug.RandomRollback")
bool FRecallRollbackRandomDebugTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	FTestSimulation Simulation;
	Simulation.GetReceivedFrame = MakeDelay(3);
	Simulation.ShouldRandomRollback = [&Simulation] { return Simulation.CurrentFrame % 10 == 0; };
	Simulation.Run(96);

	TestEqual(TEXT("Rollbacks"), Simulation.Rollbacks.Num(), 9);
	for (const FRecallRollbackRequest& Rollback : Simulation.Rollbacks)
	{
		TestTrue(TEXT("Not reported as a desync"), Rollback.Reason == ERecallRollbackReason::Debug);
	}
	TestSimulation(*this, TEXT("Random rollback"), Simulation);

#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	// The delay between two rollbacks is picked between its min and max
	const IConsoleVariable* MinVar = IConsoleManager::Get().FindConsoleVariable(TEXT("recall.rollback.RandomRollbackTimerMin"));
	const IConsoleVariable* MaxVar = IConsoleManager::Get().FindConsoleVariable(TEXT("recall.rollback.RandomRollbackTimerMax"));
	if (TestNotNull(TEXT("Min timer"), MinVar) && TestNotNull(TEXT("Max timer"), MaxVar) && MinVar->GetFloat() < MaxVar->GetFloat())
	{
		bool bIsRandom = false;
		const float FirstTimer = Recall::Rollback::Utils::DebugRandomRollbackTimer();
		for (int32 Index = 0; Index < 100; ++Index)
		{
			const float Timer = Recall::Rollback::Utils::DebugRandomRollbackTimer();
			TestTrue(TEXT("The timer is in range"), Timer >= MinVar->GetFloat() && Timer <= MaxVar->GetFloat());
			bIsRandom |= Timer != FirstTimer;
		}
		TestTrue(TEXT("The timer is random"), bIsRandom);
	}
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT

	return true;
}

/**
 * Rules
 */

RECALL_ROLLBACK_TEST(FRecallRollbackRulesTest, "Rules")
bool FRecallRollbackRulesTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;
	using namespace Recall::Rollback::Utils;

	TestTrue(TEXT("Sync the confirm frame"), CanSyncFrame(MakeContext(20, 10), 10));
	TestFalse(TEXT("Do not sync past the confirm frame"), CanSyncFrame(MakeContext(20, 10), 11));
	TestTrue(TEXT("Debug rollbacks sync past the confirm frame"), CanSyncFrame(MakeContext(20, 10, 1), 11));

	TestFalse(TEXT("Never forced by default"), ShouldForceRollback(MakeContext(20, 20), 19));
	TestTrue(TEXT("Forced at the limit"), ShouldForceRollback(MakeContext(20, 20, 3), 17));
	TestFalse(TEXT("Not forced past the limit"), ShouldForceRollback(MakeContext(20, 20, 3), 16));

	TestEqual(TEXT("Replay: sync until the confirm frame"), GetReplaySyncFrame(MakeContext(20, 15)), 15u);
	TestEqual(TEXT("Replay: everything is confirmed"), GetReplaySyncFrame(MakeContext(20, 20)), 20u);
	TestEqual(TEXT("Replay: do not sync past the current frame"), GetReplaySyncFrame(MakeContext(20, 25)), 20u);
	TestEqual(TEXT("Replay: keep the frames of the next debug rollback"), GetReplaySyncFrame(MakeContext(20, 20, 3)), 17u);
	TestEqual(TEXT("Replay: debug rollback past the confirm frame"), GetReplaySyncFrame(MakeContext(20, 10, 3)), 10u);
	TestEqual(TEXT("Replay: more debug frames than available"), GetReplaySyncFrame(MakeContext(2, 2, 8)), 0u);

	return true;
}

RECALL_ROLLBACK_TEST(FRecallRollbackComparatorTest, "Comparator")
bool FRecallRollbackComparatorTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	const FRecallSynchronizationFrameComparator Comparator = MakeComparator(10, 1);
	TestTrue(TEXT("Same"), Comparator == MakeComparator(10, 1));
	TestTrue(TEXT("Different frame"), Comparator != MakeComparator(11, 1));
	TestTrue(TEXT("Different input"), Comparator != MakeComparator(10, 2));

	FRecallSynchronizationFrameComparator Other = Comparator;
	Other.WorldComparators[0].PlayerInputs[0].PlayerId = TEXT("Other");
	TestTrue(TEXT("Different player"), Comparator != Other);

	Other = Comparator;
	Other.WorldComparators[0].PlayerInputs.AddDefaulted();
	TestTrue(TEXT("A player joined"), Comparator != Other);

	Other = Comparator;
	Other.WorldComparators[0].PlayerInputs.Reset();
	TestTrue(TEXT("A player left"), Comparator != Other);

	Other = Comparator;
	Other.WorldComparators.AddDefaulted();
	TestTrue(TEXT("Different world count"), Comparator != Other);

	// The player moved to another world
	Other = Comparator;
	Other.WorldComparators.AddDefaulted();
	FRecallSynchronizationFrameComparator Moved = Other;
	Moved.WorldComparators.Swap(0, 1);
	TestTrue(TEXT("Player in another world"), Other != Moved);

	return true;
}

/**
 * Frames
 */

RECALL_ROLLBACK_TEST(FRecallRollbackProcessFramesTest, "FrameManager.ProcessFrames")
bool FRecallRollbackProcessFramesTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	constexpr uint16 WrongInput = 1;

	{
		FRecallRollbackFrameManager FrameManager;
		TestFalse(TEXT("Empty: no rollback"), FrameManager.ProcessFrames(MakeContext(10, 10), &GetReason).IsSet());
		TestEqual(TEXT("Empty: last synced frame"), FrameManager.GetLastSyncedFrame(), 0u);
	}

	{
		FRecallRollbackFrameManager FrameManager;
		FrameManager.Reset(10);
		AddFrame(FrameManager, 10);
		AddFrame(FrameManager, 11);
		AddFrame(FrameManager, 12);
		AddFrame(FrameManager, 13);

		TestFalse(TEXT("Synced: no rollback"), FrameManager.ProcessFrames(MakeContext(14, 12), &GetReason).IsSet());
		TestEqual(TEXT("Synced: until the confirm frame"), FrameManager.GetLastSyncedFrame(), 12u);
		TestNull(TEXT("Synced: older frames are removed"), FrameManager.FindFrame(11));
		TestNotNull(TEXT("Synced: the last synced frame is kept"), FrameManager.FindFrame(12));
		TestNotNull(TEXT("Synced: unconfirmed frames are kept"), FrameManager.FindFrame(13));
	}

	// The first wrong frame is restored
	{
		FRecallRollbackFrameManager FrameManager;
		FrameManager.Reset(10);
		AddFrame(FrameManager, 10);
		AddFrame(FrameManager, 11);
		AddFrame(FrameManager, 12, WrongInput);
		AddFrame(FrameManager, 13, WrongInput);

		const TOptional<FRecallRollbackRequest> Rollback = FrameManager.ProcessFrames(MakeContext(14, 13), &GetReason);
		if (TestTrue(TEXT("Desync: rollback"), Rollback.IsSet()))
		{
			TestTrue(TEXT("Desync: reason"), Rollback->Reason == ERecallRollbackReason::Desync);
			TestEqual(TEXT("Desync: restore the first wrong frame"), Rollback->Snapshot->Frame, 12u);
		}
		TestEqual(TEXT("Desync: synced until the wrong frame"), FrameManager.GetLastSyncedFrame(), 11u);

		FrameManager.RemoveFramesAfter(12);
		TestNotNull(TEXT("Desync: the last synced frame is kept"), FrameManager.FindFrame(11));
		TestNotNull(TEXT("Desync: the restored frame is kept"), FrameManager.FindFrame(12));
		TestNull(TEXT("Desync: the frames after are removed"), FrameManager.FindFrame(13));
	}

	// A synced frame is final, it should not be compared again
	{
		FRecallRollbackFrameManager FrameManager;
		FrameManager.Reset(10);
		AddFrame(FrameManager, 10, WrongInput);
		TestFalse(TEXT("Already synced: no rollback"), FrameManager.ProcessFrames(MakeContext(11, 11), &GetReason).IsSet());
	}

	// The last synced frame is not saved
	for (const uint32 ConfirmFrame : { 11u, 12u })
	{
		FRecallRollbackFrameManager FrameManager;
		FrameManager.Reset(5);
		AddFrame(FrameManager, 12, WrongInput);

		const bool bIsConfirmed = ConfirmFrame == 12;
		TestEqual(TEXT("Missing frames: rollback"),
			FrameManager.ProcessFrames(MakeContext(13, ConfirmFrame), &GetReason).IsSet(), bIsConfirmed);
		TestEqual(TEXT("Missing frames: last synced frame"), FrameManager.GetLastSyncedFrame(), 5u);
	}

	return true;
}

RECALL_ROLLBACK_TEST(FRecallRollbackForceSyncTest, "FrameManager.ForceSyncToFrame")
bool FRecallRollbackForceSyncTest::RunTest(const FString& Parameters)
{
	using namespace RecallTestSuite::Rollback;

	FRecallRollbackFrameManager FrameManager;
	FrameManager.ForceSyncToFrame(10);
	TestEqual(TEXT("Empty"), FrameManager.GetLastSyncedFrame(), 0u);

	FrameManager.Reset(10);
	AddFrame(FrameManager, 10);
	AddFrame(FrameManager, 11);
	AddFrame(FrameManager, 14);

	FrameManager.ForceSyncToFrame(9);
	TestEqual(TEXT("Never goes backward"), FrameManager.GetLastSyncedFrame(), 10u);

	FrameManager.ForceSyncToFrame(13);
	TestEqual(TEXT("Newest frame before the target"), FrameManager.GetLastSyncedFrame(), 11u);
	TestNull(TEXT("Older frames are removed"), FrameManager.FindFrame(10));
	TestNotNull(TEXT("Newer frames are kept"), FrameManager.FindFrame(14));

	FrameManager.ForceSyncToFrame(14);
	TestEqual(TEXT("The target itself"), FrameManager.GetLastSyncedFrame(), 14u);

	return true;
}

RECALL_ROLLBACK_TEST(FRecallRollbackFrameBufferTest, "FrameBuffer")
bool FRecallRollbackFrameBufferTest::RunTest(const FString& Parameters)
{
	FRecallRollbackFrameBuffer FrameBuffer;
	TestTrue(TEXT("Starts empty"), FrameBuffer.IsEmpty());

	constexpr uint32 BufferSize = RECALL_ROLLBACK_FRAME_BUFFER;
	constexpr uint32 FrameCount = BufferSize * 3 + 5;
	for (uint32 Frame = 0; Frame < FrameCount; ++Frame)
	{
		if (FrameBuffer.Num() == RECALL_ROLLBACK_FRAME_BUFFER)
		{
			FrameBuffer.PopFront();
		}
		FrameBuffer.Add_GetRef().Comparator.Frame = Frame;
	}

	TestEqual(TEXT("Buffer is full"), FrameBuffer.Num(), RECALL_ROLLBACK_FRAME_BUFFER);

	TSet<const FRecallMultiSimSnapshot*> Snapshots;
	for (int32 Index = 0; Index < FrameBuffer.Num(); ++Index)
	{
		const uint32 ExpectedFrame = FrameCount - BufferSize + static_cast<uint32>(Index);
		TestEqual(TEXT("Frames stay ordered"), FrameBuffer[Index].Comparator.Frame, ExpectedFrame);
		Snapshots.Add(FrameBuffer[Index].Snapshot.Get());
	}
	TestEqual(TEXT("Frames do not share their snapshot"), Snapshots.Num(), RECALL_ROLLBACK_FRAME_BUFFER);

	FrameBuffer.Pop(2);
	TestEqual(TEXT("Pop removes the newest frames"), FrameBuffer.Last().Comparator.Frame, FrameCount - 3);

	FrameBuffer.PopFront(2);
	TestEqual(TEXT("PopFront removes the oldest frames"), FrameBuffer[0].Comparator.Frame, FrameCount - BufferSize + 2);

	FrameBuffer.Reset();
	TestTrue(TEXT("Empty after reset"), FrameBuffer.IsEmpty());

	return true;
}

#undef RECALL_ROLLBACK_TEST

#endif // WITH_DEV_AUTOMATION_TESTS
