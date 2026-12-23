// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "System/Entity/RecallEntitySubsystem.h"

#include "Component/RecallEntityComponent.h"
#include "Desync/RecallDesyncLog.h"
#include "Engine/World.h"
#include "MassEntityManager.h"
#include "MassEntityUtils.h"
#include "MassEntityView.h"
#include "MassObserverNotificationTypes.h"
#include "Settings/RecallSimulationSettings.h"
#include "System/Entity/RecallMassEntityManagerOps.h"
#include "System/Entity/Snapshot/RecallEntitySnapshotTypes.h"

URecallEntitySubsystem::URecallEntitySubsystem()
	: Super()
{
}

void URecallEntitySubsystem::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	URecallEntitySubsystem* This = CastChecked<URecallEntitySubsystem>(InThis);
	Collector.AddPropertyReferencesWithStructARO(FRecallEntityRegistry::StaticStruct(), &This->Tracker.GetMutableRegistryForGC(), This);

	Super::AddReferencedObjects(InThis, Collector);
}

void URecallEntitySubsystem::Deinitialize()
{
	EntityManagerOps.Reset();

	Super::Deinitialize();
}

FRecallMassEntityManagerOps& URecallEntitySubsystem::GetEntityManagerOps() const
{
	if (!EntityManagerOps.IsValid())
	{
		const UWorld* World = GetWorld();
		checkf(IsValid(World), TEXT("%hs Invalid world"), __FUNCTION__);
		EntityManagerOps = MakeUnique<FRecallMassEntityManagerOps>(UE::Mass::Utils::GetEntityManagerChecked(*World));
	}
	return *EntityManagerOps;
}

void URecallEntitySubsystem::Start(const FRecallSimulationStartParams& Params)
{
	CreateStaticEntities_Internal();
}

void URecallEntitySubsystem::Reset()
{
	const UWorld* World = GetWorld();
	if (ensureMsgf(IsValid(World), TEXT("Invalid world")))
	{
		Tracker.Reset(GetEntityManagerOps());
	}
}

void URecallEntitySubsystem::Save(const FRecallSnapshotContext& Context, FInstancedStruct& OutSnapshot)
{
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Save);
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallEntitySubsystem::Save"));

	const UWorld* World = GetWorld();
	if (!ensureMsgf(World,
		TEXT("%hs Invalid world"), __FUNCTION__))
	{
		return;
	}
	
	// The rollback keeps saving in the same snapshots: keep the previous data so the tracker can reuse its memory.
	if (OutSnapshot.GetPtr<FRecallEntityManagerSnapshot>() == nullptr)
	{
		OutSnapshot.InitializeAs<FRecallEntityManagerSnapshot>();
	}

	Tracker.Save(GetEntityManagerOps(), OutSnapshot.GetMutable<FRecallEntityManagerSnapshot>());
}

void URecallEntitySubsystem::PreRestore(const FRecallSnapshotContext& Context, const FInstancedStruct& InSnapshot)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallEntitySubsystem::PreRestore"));
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_PreRestore);

	const FRecallEntityManagerSnapshot* InData = InSnapshot.GetPtr<FRecallEntityManagerSnapshot>();
	if (InData == nullptr)
	{
		return;
	}
	
	// Generate our archetypes to be up to date (and have all the required const shared fragments ready)
	if (IsInGameThread())
	{
		EntityConfigAssetCache.Reset(InData->EntityRegistry.BuiltEntityConfigs.Num());
		for (const FSoftObjectPath& BuiltEntityConfig : InData->EntityRegistry.BuiltEntityConfigs)
		{
			const UMassEntityConfigAsset* EntityConfigAsset = CastChecked<UMassEntityConfigAsset>(BuiltEntityConfig.TryLoad());
			const FMassEntityTemplate& EntityTemplate = EntityConfigAsset->GetConfig().GetOrCreateEntityTemplate(*GetWorld());
			EntityConfigAssetCache.Add(EntityConfigAsset);
		}
	}
}

void URecallEntitySubsystem::Restore(const FRecallSnapshotContext& Context, const FInstancedStruct& InSnapshot)
{
	
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(TEXT("URecallEntitySubsystem::Restore"));
	QUICK_SCOPE_CYCLE_COUNTER(Recall_Entity_Restore);

	const UWorld* World = GetWorld();
	const FRecallEntityManagerSnapshot* InData = InSnapshot.GetPtr<FRecallEntityManagerSnapshot>();
	if (InData == nullptr || !ensureMsgf(World,
		TEXT("%hs Invalid world"), __FUNCTION__))
	{
		return;
	}

	Tracker.Restore(GetEntityManagerOps(), *InData);
}

void URecallEntitySubsystem::RegisterEntityComponent(URecallEntityComponent* EntityComponent)
{
	EntityComponents.Add(EntityComponent);
}

void URecallEntitySubsystem::ShutdownEntityComponent(URecallEntityComponent* EntityComponent)
{
	EntityComponents.Remove(EntityComponent);
}

void URecallEntitySubsystem::CreateStaticEntities_Internal()
{
	UWorld* World = GetWorld();
	if (World == NULL)
	{
		return;
	}

	Tracker.BeginStaticEntities(GetEntityManagerOps());

	TArray<URecallEntityComponent*> OrderedEntityComponent = EntityComponents;
	OrderedEntityComponent.StableSort([](const URecallEntityComponent& lEntityComponent, const URecallEntityComponent& rEntityComponent)
	{
		// Create our non-mutable entities first so they can be skipped during rollback
		if (lEntityComponent.IsMutableEntity() != rEntityComponent.IsMutableEntity())
		{
			return !lEntityComponent.IsMutableEntity();
		}

		return lEntityComponent.GetEntityAssetName() < rEntityComponent.GetEntityAssetName();
	});

	for (const URecallEntityComponent* EntityComponent : OrderedEntityComponent)
	{
		if (EntityComponent == nullptr) 
		{
			continue;
		}

#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		if (bDebugEmptyLevel && !EntityComponent->ShouldSpawnInEmptyLevel())
		{
			continue;
		}
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT

		const bool bMutable = EntityComponent->IsMutableEntity();
		
		// Check if this entity should be skipped for streaming
		const URecallSimulationSettings* SimSettings = GetDefault<URecallSimulationSettings>();
		const bool bGlobalStreamingEnabled = SimSettings && SimSettings->StreamingConfig.bEnableEntityStreaming;
		
		if (bMutable && bGlobalStreamingEnabled && EntityComponent->IsStreamingEnabled())
		{
			// Skip entity creation - streaming subsystem will handle spawning during Start()
			continue;
		}
		
		const int32 StaticEntitySerialNumber = bMutable ? INDEX_NONE : Tracker.AddStaticEntity();

		const FMassEntityHandle CreatedEntity = BuildEntityFromComponent(EntityComponent);

#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
		if (!bMutable && CreatedEntity.IsValid())
		{
			checkf(StaticEntitySerialNumber == CreatedEntity.SerialNumber,
				TEXT("%hs Static entities should be properly registered"), __FUNCTION__);
		}
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	}
}

void URecallEntitySubsystem::CreateEntities(const TObjectPtr<const UMassEntityConfigAsset>& EntityConfigAsset, int32 Count, TArray<FMassEntityHandle>& OutEntities)
{
	CreateEntities_Internal(EntityConfigAsset, Count, OutEntities);
}

bool URecallEntitySubsystem::CreateEntities_Internal(const TObjectPtr<const UMassEntityConfigAsset>& EntityConfigAsset, int32 Count, TArray<FMassEntityHandle>& OutEntities)
{
	if (IsValid(EntityConfigAsset))
	{
		Tracker.AddBuiltEntityConfig(FSoftObjectPath(EntityConfigAsset));
		EntityConfigAssetCache.Add(EntityConfigAsset);
		CreateEntities_Internal(EntityConfigAsset->GetConfig(), Count, OutEntities);
		return true;
	}
	return false;
}

void URecallEntitySubsystem::CreateControllerEntity(const TObjectPtr<const UMassEntityConfigAsset>& EntityConfigAsset,
	FMassEntityHandle& OutEntity, const FRecallControllerEntitySpawnParameters& InParams)
{
	const UWorld* World = GetWorld();
	if (!ensureMsgf(IsValid(World), TEXT("Invalid world")) || !IsValid(EntityConfigAsset))
	{
		return;
	}

	if (!InParams.OwnerControllerId.IsEmpty())
	{
		ControllerEntityCreationContext = MakeUnique<FRecallControllerEntityCreationContext>(FRecallControllerEntityCreationContext{
			InParams.OwnerControllerId, EntityConfigAsset, InParams.SpawnParameters });
	}

	TArray<FMassEntityHandle> Entities;
	CreateEntities_Internal(EntityConfigAsset, 1, Entities);

	check(Entities.Num() == 1);
	OutEntity = Entities[0];

	ControllerEntityCreationContext.Reset();

#if RECALL_DESYNC_LOG
	const FRecallMassEntityManagerOps& Ops = GetEntityManagerOps();
	int32 AbsoluteIndex = INDEX_NONE, ChunkIndex = INDEX_NONE;
	// The archetype only gets an id once a snapshot used it, so the first controller of an archetype has none yet.
	const FRecallArchetypeId ArchetypeId = Ops.FindEntityArchetype(OutEntity);
	if (ArchetypeId != INDEX_NONE)
	{
		Ops.GetEntityIndexInArchetype(OutEntity, ArchetypeId, AbsoluteIndex, ChunkIndex);
	}
	RECALL_DESYNC_LOG_STR(World, ControllerEntityCreated,
		FString::Printf(TEXT("ControllerID: %s, Entity: %s, AbsoluteIndex: %d, ChunkIndex: %d"),
			*InParams.OwnerControllerId, *OutEntity.DebugGetDescription(), AbsoluteIndex, ChunkIndex));
#endif // RECALL_DESYNC_LOG
}

void URecallEntitySubsystem::CreateEntities_Internal(const FMassEntityConfig& EntityConfig, int32 Count, TArray<FMassEntityHandle>& OutEntities)
{
	const UWorld* World = GetWorld();
	if (ensureMsgf(IsValid(World), TEXT("Invalid world")))
	{
		const FMassEntityTemplate& EntityTemplate = EntityConfig.GetOrCreateEntityTemplate(*World);
		if (EntityTemplate.IsValid())
		{
			GetEntityManagerOps().CreateEntities(EntityTemplate, Count, OutEntities);
		}
	}
}

FRecallControllerEntityData URecallEntitySubsystem::GetControllerEntityData(const FString& ControllerID) const
{
	const UWorld* World = GetWorld();
	checkf(IsValid(World), TEXT("Invalid world"));

	return Tracker.GetControllerEntityData(GetEntityManagerOps(), ControllerID);
}

bool URecallEntitySubsystem::FindOwnerControllerId(const FMassEntityHandle& Entity, FString& OutControllerID) const
{
	return Tracker.FindOwnerControllerId(Entity, OutControllerID);
}

bool URecallEntitySubsystem::FindControllerOwnedEntity(const FString& ControllerID, FMassEntityHandle& OutEntity) const
{
	return Tracker.FindControllerOwnedEntity(ControllerID, OutEntity);
}

void URecallEntitySubsystem::RegisterControllerEntity(const FString& ControllerID, const FMassEntityHandle& Entity, const TObjectPtr<const UMassEntityConfigAsset>& EntityConfigAsset)
{
	Tracker.RegisterControllerEntity(ControllerID, Entity, EntityConfigAsset);
}

void URecallEntitySubsystem::UnregisterControllerEntity(const FString& ControllerID)
{
	Tracker.UnregisterControllerEntity(ControllerID);
}

bool URecallEntitySubsystem::HasControllerOwnedEntity(const FString& ControllerID) const
{
	return Tracker.HasControllerOwnedEntity(ControllerID);
}

TArray<FString> URecallEntitySubsystem::GetControllerIDs() const
{
	return Tracker.GetControllerIDs();
}

TArray<FMassEntityHandle> URecallEntitySubsystem::GetControllerEntities() const
{
	return Tracker.GetControllerEntities();
}

int32 URecallEntitySubsystem::GetControllerCount() const
{
	return Tracker.GetControllerCount();
}

const FRecallControllerEntityCreationContext& URecallEntitySubsystem::PeekControllerEntityCreationContext() const
{
	checkf(ControllerEntityCreationContext.IsValid(), TEXT("%hs No controller entity creation context available"), __FUNCTION__);
	return *ControllerEntityCreationContext;
}

FMassEntityHandle URecallEntitySubsystem::CreateStreamingEntity(const URecallEntityComponent* EntityComponent)
{
	return BuildEntityFromComponent(EntityComponent);
}

FMassEntityHandle URecallEntitySubsystem::BuildEntityFromComponent(const URecallEntityComponent* EntityComponent)
{
	if (!EntityComponent)
	{
		return FMassEntityHandle();
	}

	// Create our entities
	const FMassEntityConfig& EntityConfig = EntityComponent->GetEntityConfig();
	
	TArray<FMassEntityHandle> Entities;
	CreateEntities_Internal(EntityConfig, 1, Entities);

	checkf(Entities.Num() == 1,
		TEXT("%hs One entity should be created for each entity component"), __FUNCTION__);

	// Apply object fragment initializers if available
	if (Entities.Num() > 0)
	{
		ApplyObjectFragmentInitializers(EntityComponent, Entities[0]);
		return Entities[0];
	}

	return FMassEntityHandle();
}

void URecallEntitySubsystem::ApplyObjectFragmentInitializers(const URecallEntityComponent* EntityComponent, const FMassEntityHandle& Entity)
{
	if (!EntityComponent)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	FMassEntityManager& EntityManager = UE::Mass::Utils::GetEntityManagerChecked(*World);

	// Initialize our static entities from the Actor.
	const FMassEntityConfig& EntityConfig = EntityComponent->GetEntityConfig();
	const FMassEntityTemplate& EntityTemplate = EntityConfig.GetOrCreateEntityTemplate(*World);
	
	if (EntityTemplate.IsValid() && EntityTemplate.GetObjectFragmentInitializers().Num())
	{
		const TConstArrayView<FMassEntityTemplateData::FObjectFragmentInitializerFunction> ObjectFragmentInitializers = EntityTemplate.GetObjectFragmentInitializers();

		FMassEntityView EntityView(EntityManager, Entity);

		AActor* Owner = EntityComponent->GetOwner();
		check(Owner);
		
		for (const FMassEntityTemplateData::FObjectFragmentInitializerFunction& Initializer : ObjectFragmentInitializers)
		{
			Initializer(*Owner, EntityView, EMassTranslationDirection::ActorToMass);
		}
	}
}
