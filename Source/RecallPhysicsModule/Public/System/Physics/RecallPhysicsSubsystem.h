// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "System/JPRPhysicsSubsystem.h"
#include "System/Interface/RecallSimulationReactSystemInterface.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "Physics/JPRPhysicsShapeTypes.h"
#include "Physics/RecallPhysicsHitEvent.h"
#include "Physics/RecallPhysicsTypes.h"
#include "System/Physics/RecallPhysicsBodyTracker.h"

#include "RecallPhysicsSubsystem.generated.h"

DECLARE_LOG_CATEGORY_EXTERN(LogRecallPhysics, Log, All);

class UJPRPhysicsObjectFactory;
class FRecallPhysicsSnapshotOps;
class FRecallPhysicsBodyView;
class FConstRecallPhysicsBodyView;
struct FActorsInitializedParams;
struct FMassEntityHandle;

UCLASS()
class RECALLPHYSICSMODULE_API URecallPhysicsSubsystem : public UJPRPhysicsSubsystem, public IRecallSimulationReactSystemInterface
{
	GENERATED_BODY()

public:
	template<typename T=FJPRPhysicsShape>
	FRecallPhysicsBodyHandle CreateShape(const FMassEntityHandle& Entity, const T& Shape, const FJPRPhysicsBodyParameters& Params)
	{
		// Make sure that we do not call this outside of the simulation.
		CheckSimulationProcessingPhase();
		
		FRecallPhysicsBodyHandle Handle;
		CreateShape_Internal(Entity, FInstancedStruct::Make<T>(Shape), Params, Handle);
		return Handle;
	}

	template<typename T=FJPRPhysicsShape>
	void CreateStaticShape(const T& Shape, const FVector& Location, const FQuat& Rotation, float Friction)
	{
		CreateStaticShape_Internal(FInstancedStruct::Make<T>(Shape), Location, Rotation, Friction);
	}

	template<typename T=FJPRPhysicsShape>
	FRecallPhysicsBodyHandle CreateMutableStaticShape(const T& Shape, const FVector& Location, const FQuat& Rotation, float Friction)
	{
		return CreateMutableStaticShape_Internal(FInstancedStruct::Make<T>(Shape), Location, Rotation, Friction);
	}

	void CreateFixedConstrain(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2);
	void RemoveAllConstrains(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2);

	/** Releases the body and invalidates the handle of the caller. */
	void ReleaseBody(FRecallPhysicsBodyHandle& Handle);
	/** Releases many bodies at once (much cheaper than ReleaseBody per body) and invalidates the handles. */
	void ReleaseBodies(TArrayView<FRecallPhysicsBodyHandle> Handles);
	FRecallPhysicsBodyView GetMutableBody(const FRecallPhysicsBodyHandle& Handle);
	FConstRecallPhysicsBodyView GetBody(const FRecallPhysicsBodyHandle& Handle) const;

	void SetLayerOverride(const FRecallPhysicsBodyHandle& Handle, uint16 Layer);
	void ClearLayerOverride(const FRecallPhysicsBodyHandle& Handle);
	bool HasLayerOverride(const FRecallPhysicsBodyHandle& Handle) const;

	void SetMotionType(const FRecallPhysicsBodyHandle& Handle, EJPRPhysicsMotionType MotionType, EJPRPhysicsActivation ActivationMode = EJPRPhysicsActivation::Activate);
	void ResetMotionType(const FRecallPhysicsBodyHandle& Handle);

	void GenerateHitEvents(const TSet<FRecallPhysicsBodyHandle>& GeneratesHitEventsBodyHandles);
	TArray<FRecallPhysicsHitEvent> GetHitEvents(const FRecallPhysicsBodyHandle& Handle) const;
	/**
	 * The hit events of the body, or nullptr if it has none. No copy and no lock: hit events are only written by
	 * GenerateHitEvents (EndPhysics) and ResetHitEvents (FrameEnd), so this is safe from parallel processors running
	 * between those two. The pointer is invalidated by ResetHitEvents.
	 */
	const TArray<FRecallPhysicsHitEvent>* FindHitEvents(const FRecallPhysicsBodyHandle& Handle) const;
	bool HasHitEvent(const FRecallPhysicsBodyHandle& Handle) const;
	void ResetHitEvents();

	int32 GetNumContactEvents() const;

	TWeakObjectPtr<const class UJPRPhysicsLayerDataAsset> GetPhysicsLayer() const;

public:
	virtual void TickPhysics(float DeltaTime);

public:
	// USubsystem implementation Begin
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	// USubsystem implementation End

	// FTickableGameObject implementation Begin
	virtual bool IsTickable() const override { return false; }
	// FTickableGameObject implementation End
	
	// IRecallSimulationReactSystemInterface implementation Begin
	virtual void Start(const FRecallSimulationStartParams& Params) override;
	virtual int32 GetStartOrderPriority() const override { return Recall::SimReactSystem::StartOrder::HighPriority; }
	virtual void Reset() override;
	virtual void Save(const FRecallSnapshotContext& Context, FInstancedStruct& OutSnapshot) override;
	virtual void Restore(const FRecallSnapshotContext& Context, const FInstancedStruct& InSnapshot) override;
	// IRecallSimulationReactSystemInterface implementation End

protected:
	virtual void ReleasePhysicsObjects();
	virtual bool ShouldGenerateHitEvent(const uint32 BodyID) const;
	
	// UJPRPhysicsSubsystem implementation Begin
	virtual void SetBodyObjectLayer(uint32 BodyID, uint16 Layer) override;
	virtual EJPRPhysicsMotionType GetBodyMotionType(uint32 BodyID) const override;
	virtual void SetBodyMotionType(uint32 BodyID, EJPRPhysicsMotionType MotionType, EJPRPhysicsActivation ActivationMode) override;
	virtual bool CreateFixedConstraint(uint32 BodyID1, uint32 BodyID2, bool bActivate) override;
	virtual void RemoveFixedConstraints(uint32 BodyID1, uint32 BodyID2) override;
	virtual TArray<FJPRContactEvent> ConsumeContactEvents() override;
	virtual int32 GetNumPendingContactEvents() const override;
	virtual bool ShouldRestorePhysicsBody(const uint32 BodyID) const override;
	// UJPRPhysicsSubsystem implementation End

	void CreateStaticShape_Internal(const FInstancedStruct& Shape, const FVector& Location, const FQuat& Rotation, float Friction);

	FRecallPhysicsBodyHandle CreateMutableStaticShape_Internal(const FInstancedStruct& Shape, const FVector& Location,
		const FQuat& Rotation, float Friction);

	void CreateShape_Internal(const FMassEntityHandle& Entity, const FInstancedStruct& Shape,
		const FJPRPhysicsBodyParameters& Params, FRecallPhysicsBodyHandle& Handle);
	void CheckSimulationProcessingPhase() const;
	
protected:
	// Production IRecallPhysicsBodyOps: needs the protected creation and Jolt entry points.
	friend class FRecallPhysicsSnapshotOps;

	// Owns the bodies and all the logic on them (creation, release, constraints, overrides, snapshots). This subsystem
	// only adds locking and phase checks, and provides the Jolt backend (FRecallPhysicsSnapshotOps).
	FRecallPhysicsBodyTracker Tracker;

	TMap<FRecallPhysicsBodyHandle, TArray<FRecallPhysicsHitEvent>> HitEvents;

protected:
	UPROPERTY(Transient)
	TWeakObjectPtr<class ALandscape> LandscapeActor;
	UPROPERTY(Transient)
	TWeakObjectPtr<class URecallEntitySubsystem> EntitySystem;

	mutable FCriticalSection DataGuard;
	mutable FCriticalSection HitEventGuard;

	template<typename ShapeType>
	FRecallPhysicsBodyHandle RegisterPhysicsBody(const FMassEntityHandle& Entity, const TSharedPtr<FJPRPhysicsBody>& Body, const ShapeType& Shape)
	{
		FRecallPhysicsBodyHandle Handle;
		RegisterPhysicsBody_Internal(Entity, Body, FInstancedStruct::Make<ShapeType>(Shape), Handle);
		return Handle;
	}

	void ReleaseBody_Internal(const FRecallPhysicsBodyHandle& Handle, bool bCleanUp = false);

	void OnActorsInitialized(const FActorsInitializedParams& Params);
};

template<>
struct TMassExternalSubsystemTraits<URecallPhysicsSubsystem> final
{
	enum
	{
		GameThreadOnly = false
	};
};
