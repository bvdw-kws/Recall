// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"

class IRecallObjectPoolInterface;
class URecallObjectPoolContainer;
struct FInstancedStruct;

/**
 * Set of actor pools by pool name, built from actor descriptions.
 * Not thread safe. The owner must lock if needed, keep the containers alive (UPROPERTY) and own the serial number generator.
 */
class RECALLSIMULATION_API FRecallActorPoolCollection
{
public:
	/** @param Desc Must derive from FRecallActorRepresentationDesc. */
	static FName GetPoolName(const FInstancedStruct& Desc);

	/**
	 * @param PoolName Name of the pool for this description, see GetPoolName.
	 * @param AcquireContainer Provides the container of a new pool. Only called when the pool does not exist.
	 */
	TSharedPtr<IRecallObjectPoolInterface> FindOrCreatePool(const FName& PoolName, const FInstancedStruct& Desc,
		const TWeakPtr<int32>& SerialNumberGenerator,
		TFunctionRef<URecallObjectPoolContainer*(const FName& PoolName)> AcquireContainer);

	TSharedPtr<IRecallObjectPoolInterface> FindPool(const FName& PoolName) const;

	const TMap<FName, TSharedPtr<IRecallObjectPoolInterface>>& GetPools() const { return PoolMap; }

	void FlushCommands();
	void ReleaseAllObjects();

private:
	TMap<FName, TSharedPtr<IRecallObjectPoolInterface>> PoolMap;
};
