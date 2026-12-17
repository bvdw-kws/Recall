// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "Mass/EntityElementTypes.h"

#include "RecallControllerOwnedFragments.generated.h"

/** On an entity belonging to a controller, so to a player or a bot, such as a grid cursor. */
USTRUCT()
struct RECALLSIMULATION_API FRecallControllerOwnedFragment : public FMassFragment
{
	GENERATED_BODY()

	/** FRecallControllerFragment::ControllerID of the owner, empty when the entity belongs to nobody. */
	UPROPERTY(VisibleAnywhere)
	FString ControllerID;
};

template <>
struct TMassFragmentTraits<FRecallControllerOwnedFragment> final
{
	enum { AuthorAcceptsItsNotTriviallyCopyable = true };
};
