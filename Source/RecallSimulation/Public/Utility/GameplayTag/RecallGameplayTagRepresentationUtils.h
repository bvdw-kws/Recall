// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"

class AActor;
struct FRecallGameplayTagFragment;

namespace Recall::GameplayTag::Utils
{
	/** Notifies an actor implementing URecallActorGameplayTagInterface of the gameplay tags of its entity. */
	RECALLSIMULATION_API void RenderGameplayTags(AActor* Actor, const FRecallGameplayTagFragment& GameplayTagFragment);
}
