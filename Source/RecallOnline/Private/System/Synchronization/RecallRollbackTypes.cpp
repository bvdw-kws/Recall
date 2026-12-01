// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "System/Synchronization/RecallRollbackTypes.h"

DEFINE_LOG_CATEGORY(LogRecallRollback);

const TCHAR* LexToString(ERecallRollbackReason Reason)
{
	switch (Reason)
	{
	case ERecallRollbackReason::None:	return TEXT("None");
	case ERecallRollbackReason::Desync:	return TEXT("Desync");
	case ERecallRollbackReason::Debug:	return TEXT("Debug");
	default: checkNoEntry();			return TEXT("Invalid");
	}
}
