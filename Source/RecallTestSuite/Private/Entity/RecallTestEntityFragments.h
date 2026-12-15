// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"

#include "RecallTestEntityFragments.generated.h"

// Elements used by the entity automation tests (Recall.Entity.*), on a standalone Mass entity manager and on the fake.

USTRUCT()
struct FRecallTestFragmentA : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;
};

/** Bigger than FRecallTestFragmentA so archetypes with it fit fewer entities per chunk. */
USTRUCT()
struct FRecallTestFragmentB : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY()
	FVector Position = FVector::ZeroVector;

	UPROPERTY()
	int64 Counter = 0;
};

USTRUCT()
struct FRecallTestSharedFragment : public FMassSharedFragment
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Group = 0;
};

USTRUCT()
struct FRecallTestConstSharedFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Config = 0;
};

USTRUCT()
struct FRecallTestTag : public FMassTag
{
	GENERATED_BODY()
};
