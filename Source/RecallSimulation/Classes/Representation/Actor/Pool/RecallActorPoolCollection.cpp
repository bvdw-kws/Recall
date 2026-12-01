// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "RecallActorPoolCollection.h"

#include "Representation/Actor/Factory/RecallActorRepresentationPoolFactory.h"
#include "Representation/Actor/Pool/RecallObjectPoolTypes.h"
#include "Representation/Actor/RecallActorRepresentationTypes.h"
#include "StructUtils/InstancedStruct.h"

static const URecallActorRepresentationPoolFactory& GetPoolFactory(const FInstancedStruct& Desc)
{
	const FRecallActorRepresentationDesc& ActorRepresentationDesc = Desc.Get<FRecallActorRepresentationDesc>();
	check(ActorRepresentationDesc.FactoryClass);

	const URecallActorRepresentationPoolFactory* FactoryCDO = CastChecked<URecallActorRepresentationPoolFactory>(
		ActorRepresentationDesc.FactoryClass->GetDefaultObject());
	check(FactoryCDO);

	return *FactoryCDO;
}

FName FRecallActorPoolCollection::GetPoolName(const FInstancedStruct& Desc)
{
	const URecallActorRepresentationPoolFactory& Factory = GetPoolFactory(Desc);

	const FName PoolName = Factory.GetActorPoolName(Desc);
	checkf(!PoolName.IsNone(), TEXT("%hs We don't have a valid ClassName for this factory class: %s"), __FUNCTION__,
		*Factory.GetClass()->GetName());

	return PoolName;
}

TSharedPtr<IRecallObjectPoolInterface> FRecallActorPoolCollection::FindOrCreatePool(const FName& PoolName,
	const FInstancedStruct& Desc, const TWeakPtr<int32>& SerialNumberGenerator,
	TFunctionRef<URecallObjectPoolContainer*(const FName& PoolName)> AcquireContainer)
{
	if (const TSharedPtr<IRecallObjectPoolInterface>* Pool = PoolMap.Find(PoolName))
	{
		return *Pool;
	}

	// Get soft class path for async loading
	const FRecallActorRepresentationDesc& ActorRepresentationDesc = Desc.Get<FRecallActorRepresentationDesc>();
	const FSoftClassPath SoftClassPath = ActorRepresentationDesc.GetSoftClassPath();
	checkf(!SoftClassPath.IsNull(), TEXT("%hs Must have a valid class"), __FUNCTION__);

	URecallObjectPoolContainer* Container = AcquireContainer(PoolName);
	checkf(Container, TEXT("%hs No container for pool '%s'"), __FUNCTION__, *PoolName.ToString());

	// Initialize container for async loading
	Container->InitContainerAsync(PoolName, SoftClassPath, SerialNumberGenerator);

	// Verify InitContainer actually set the ClassName
	checkf(!Container->GetClassName().IsNone() && Container->GetClassName() == PoolName,
		TEXT("%hs InitContainer set wrong ClassName: Expected='%s', Got='%s'"),
		__FUNCTION__, *PoolName.ToString(), *Container->GetClassName().ToString());

	const URecallActorRepresentationPoolFactory& Factory = GetPoolFactory(Desc);
	const TSharedPtr<IRecallObjectPoolInterface> NewPool = Factory.BuildActorPool();
	NewPool->SetPoolContainer(Container);
	PoolMap.Add(PoolName, NewPool);

	return NewPool;
}

TSharedPtr<IRecallObjectPoolInterface> FRecallActorPoolCollection::FindPool(const FName& PoolName) const
{
	return PoolMap.FindRef(PoolName);
}

void FRecallActorPoolCollection::FlushCommands()
{
	for (const TPair<FName, TSharedPtr<IRecallObjectPoolInterface>>& Pool : PoolMap)
	{
		if (Pool.Value.IsValid())
		{
			Pool.Value->FlushCommands();
		}
	}
}

void FRecallActorPoolCollection::ReleaseAllObjects()
{
	for (const TPair<FName, TSharedPtr<IRecallObjectPoolInterface>>& Pool : PoolMap)
	{
		if (Pool.Value.IsValid())
		{
			Pool.Value->ReleaseAllObjects();
		}
	}
}
