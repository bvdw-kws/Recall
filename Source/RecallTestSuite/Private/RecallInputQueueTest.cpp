// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "System/Input/RecallInputQueueTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecallInputQueueFindInputTest, "Recall.Input.QueueFindInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRecallInputQueueFindInputTest::RunTest(const FString& Parameters)
{
	// Frames 10 to 39 where the input changes every 3 frames, without the frames 20 to 24
	auto MakeInput = [](uint32 Frame)
	{
		FRecallInput Input;
		Input.InputCommand = static_cast<uint16>(1 + Frame / 3);
		return Input;
	};
	auto HasFrame = [](uint32 Frame) { return Frame >= 10 && Frame < 40 && (Frame < 20 || Frame > 24); };

	FRecallInputQueueArray Queue;
	for (uint32 Frame = 10; Frame < 40; Frame++)
	{
		if (HasFrame(Frame))
		{
			TestTrue(FString::Printf(TEXT("Push frame %d"), Frame), Queue.PushFrameInput(FRecallFrameInput(Frame, MakeInput(Frame))));
		}
	}
	TestTrue(TEXT("Repeated inputs are merged"), Queue.GetItems().Num() < 25);

	for (uint32 Frame = 0; Frame < 50; Frame++)
	{
		FRecallInput Input;
		const bool bFound = Queue.FindInput(Frame, Input);
		TestEqual(FString::Printf(TEXT("Frame %d found"), Frame), bFound, HasFrame(Frame));
		if (bFound)
		{
			TestTrue(FString::Printf(TEXT("Frame %d input"), Frame), Input == MakeInput(Frame));
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
