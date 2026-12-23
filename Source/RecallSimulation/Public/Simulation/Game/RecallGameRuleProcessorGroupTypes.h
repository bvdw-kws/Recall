// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"

namespace Recall::Game::ProcessorGroupNames
{

	/** Starts and ends the match from the match timers (PrePhysics). */
	const FName GameRule					= FName(TEXT("RecallGameRule"));

	/** Advances the match time (FrameEnd), before the game rules that read it. */
	const FName MatchTime					= FName(TEXT("RecallGameRuleMatchTime"));

} // namespace Recall::Game::ProcessorGroupNames
