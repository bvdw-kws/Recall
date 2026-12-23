// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"

#include "RecallTestCommandProcessors.generated.h"

/** Waits, then defers a command that writes its id: used to check the order of the commands of parallel processors. */
UCLASS(NotBlueprintable, HideDropdown)
class URecallTestCommandProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	URecallTestCommandProcessor();

	int32 Id = 0;
	float WaitSeconds = 0.0f;
	TSharedPtr<TArray<int32>> ExecutedIds;

protected:
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
};
