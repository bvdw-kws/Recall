// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "RecallPhysicsSnapshotOps.h"

#include "Physics/JPRPhysicsShapeTypes.h"
#include "System/Physics/RecallPhysicsSnapshot.h"
#include "System/Physics/RecallPhysicsSubsystem.h"

TSharedPtr<FJPRPhysicsBody> FRecallPhysicsSnapshotOps::CreateBody(const uint32 BodyID, const FInstancedStruct& Shape, const FJPRPhysicsBodyParameters& Params)
{
	return Subsystem.CreateBodyFromShape(BodyID, Shape, Shape.Get<FJPRPhysicsShape>().FactoryClass, Params);
}

bool FRecallPhysicsSnapshotOps::CreateConstraint(const uint32 BodyID1, const uint32 BodyID2, const bool bActivate)
{
	return Subsystem.CreateFixedConstraint(BodyID1, BodyID2, bActivate);
}

void FRecallPhysicsSnapshotOps::RemoveConstraints(const uint32 BodyID1, const uint32 BodyID2)
{
	Subsystem.RemoveFixedConstraints(BodyID1, BodyID2);
}

void FRecallPhysicsSnapshotOps::RemoveAndDestroyBodies(const TConstArrayView<uint32> AddedBodyIDs, const TConstArrayView<uint32> BodyIDs)
{
	Subsystem.RemoveAndDestroyBodies(AddedBodyIDs, BodyIDs);
}

void FRecallPhysicsSnapshotOps::SetBodyObjectLayer(const uint32 BodyID, const uint16 Layer)
{
	Subsystem.SetBodyObjectLayer(BodyID, Layer);
}

EJPRPhysicsMotionType FRecallPhysicsSnapshotOps::GetBodyMotionType(const uint32 BodyID) const
{
	return Subsystem.GetBodyMotionType(BodyID);
}

void FRecallPhysicsSnapshotOps::SetBodyMotionType(const uint32 BodyID, const EJPRPhysicsMotionType MotionType, const EJPRPhysicsActivation ActivationMode)
{
	Subsystem.SetBodyMotionType(BodyID, MotionType, ActivationMode);
}

void FRecallPhysicsSnapshotOps::SaveState(const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies, TArray<uint8>& OutStateData)
{
	Subsystem.SavePhysicsState(Bodies, OutStateData);
}

bool FRecallPhysicsSnapshotOps::RestoreState(const TArray<uint8>& StateData, const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies)
{
	return Subsystem.RestorePhysicsState(StateData, Bodies);
}
