// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "RecallGameRuleBaseAsset.h"

#include "UObject/Package.h"

const FPrimaryAssetType URecallGameRuleBaseAsset::AssetType("MSGameRuleData");

URecallGameRuleBaseAsset::URecallGameRuleBaseAsset(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

FPrimaryAssetId URecallGameRuleBaseAsset::GetPrimaryAssetId() const
{
	UPackage* Package = GetOutermost();
	return FPrimaryAssetId(AssetType, Package->GetFName());
}
