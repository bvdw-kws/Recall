// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "System/Physics/RecallPhysicsBodyTracker.h"

class URecallPhysicsSubsystem;

/**
 * Production IRecallPhysicsBodyOps: the object factories and the Jolt world of the physics subsystem.
 * A friend of URecallPhysicsSubsystem so it can reach its protected Jolt entry points.
 */
class FRecallPhysicsSnapshotOps final : public IRecallPhysicsBodyOps
{
public:
	explicit FRecallPhysicsSnapshotOps(URecallPhysicsSubsystem& InSubsystem) : Subsystem(InSubsystem) {}

	virtual TSharedPtr<FJPRPhysicsBody> CreateBody(uint32 BodyID, const FInstancedStruct& Shape, const FJPRPhysicsBodyParameters& Params) override;
	virtual bool CreateConstraint(uint32 BodyID1, uint32 BodyID2, bool bActivate) override;
	virtual void RemoveConstraints(uint32 BodyID1, uint32 BodyID2) override;
	virtual void RemoveAndDestroyBodies(TConstArrayView<uint32> AddedBodyIDs, TConstArrayView<uint32> BodyIDs) override;
	virtual void SetBodyObjectLayer(uint32 BodyID, uint16 Layer) override;
	virtual EJPRPhysicsMotionType GetBodyMotionType(uint32 BodyID) const override;
	virtual void SetBodyMotionType(uint32 BodyID, EJPRPhysicsMotionType MotionType, EJPRPhysicsActivation ActivationMode) override;
	virtual void SaveState(const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies, TArray<uint8>& OutStateData) override;
	virtual bool RestoreState(const TArray<uint8>& StateData, const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies) override;

private:
	URecallPhysicsSubsystem& Subsystem;
};
