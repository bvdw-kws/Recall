// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "Utility/GameplayTag/RecallGameplayTagRepresentationUtils.h"

#include "Actor/RecallActorGameplayTagInterface.h"
#include "GameFramework/Actor.h"
#include "Simulation/GameplayTag/RecallGameplayTagFragments.h"

void Recall::GameplayTag::Utils::RenderGameplayTags(AActor* Actor, const FRecallGameplayTagFragment& GameplayTagFragment)
{
	if (!IsValid(Actor) || !Actor->GetClass()->ImplementsInterface(URecallActorGameplayTagInterface::StaticClass()))
	{
		return;
	}

	IRecallActorGameplayTagInterface::Execute_OnRenderGameplayTags(
		Actor, GameplayTagFragment.GameplayTagCountMap.GetGameplayTagCountMap());
}
