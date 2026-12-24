// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "Mass/EntityHandle.h"
#include "Physics/JPRPhysicsBody.h"
#include "Physics/RecallPhysicsBodyHandle.h"
#include "Physics/RecallPhysicsConstrainHandle.h"
#include "Physics/RecallPhysicsTypes.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/SharedStruct.h"

struct FRecallPhysicsSnapshot;
struct FJPRPhysicsBodySnapshot;

/** Book-keeping for one body owned by the physics subsystem. */
struct FRecallPhysicsBodyRef
{
	FMassEntityHandle Entity;
	TSharedPtr<FJPRPhysicsBody> Body;
	/** Shape and Params never change once the body is created, the snapshots share this instance. */
	FConstSharedStruct Shape;
	FJPRPhysicsBodyParameters Params;
	bool bRestoreBody = true;
	TUniquePtr<uint16> LayerOverride;
	TUniquePtr<EJPRPhysicsMotionType> MotionTypeOverride;
	/** The last restore that kept this body, see FRecallPhysicsBodyTracker::Restore. */
	uint32 RestoreID = 0;
};

/**
 * The physics backend the tracker drives: Jolt-level operations on body IDs, with no bookkeeping of their own.
 * URecallPhysicsSubsystem provides the production implementation (object factories + its Jolt world), automation tests
 * provide one on a standalone Jolt world. All the logic around them lives in FRecallPhysicsBodyTracker, so both run it.
 */
class IRecallPhysicsBodyOps
{
public:
	virtual ~IRecallPhysicsBodyOps() = default;

	/**
	 * Create the body object for Shape with exactly BodyID. Returns the object even when Jolt refused the body (it is
	 * still tracked, so it can be released and its handle freed); returns null only if no object could be built.
	 */
	virtual TSharedPtr<FJPRPhysicsBody> CreateBody(uint32 BodyID, const FInstancedStruct& Shape, const FJPRPhysicsBodyParameters& Params) = 0;

	/** Add a fixed constraint between two existing bodies. Returns false if Jolt refused it. */
	virtual bool CreateConstraint(uint32 BodyID1, uint32 BodyID2, bool bActivate) = 0;

	/** Remove the constraint(s) between two bodies. Must run while both bodies still exist. */
	virtual void RemoveConstraints(uint32 BodyID1, uint32 BodyID2) = 0;

	/**
	 * Remove AddedBodyIDs from the simulation, then destroy BodyIDs, in batched calls.
	 * AddedBodyIDs is a subset of BodyIDs. Both are sorted by ID.
	 */
	virtual void RemoveAndDestroyBodies(TConstArrayView<uint32> AddedBodyIDs, TConstArrayView<uint32> BodyIDs) = 0;

	virtual void SetBodyObjectLayer(uint32 BodyID, uint16 Layer) = 0;
	virtual EJPRPhysicsMotionType GetBodyMotionType(uint32 BodyID) const = 0;
	virtual void SetBodyMotionType(uint32 BodyID, EJPRPhysicsMotionType MotionType, EJPRPhysicsActivation ActivationMode) = 0;

	/** Serialize the Jolt world and the given bodies (sorted by serial number). OutStateData is overwritten, its memory is reused. */
	virtual void SaveState(const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies, TArray<uint8>& OutStateData) = 0;
	virtual bool RestoreState(const TArray<uint8>& StateData, const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies) = 0;
};

/**
 * Owns the handle -> body bookkeeping of the physics subsystem and all the logic on top of it: body creation and
 * release, constraints, layer/motion type overrides and the snapshot save/restore diff. It is a plain C++ class
 * (no UObject, no UWorld, no locking) that talks to Jolt only through IRecallPhysicsBodyOps, so automation tests run
 * the production logic on a standalone Jolt world. URecallPhysicsSubsystem adds the locking and phase checks.
 * The bookkeeping is private: it only changes through the methods below, which keep the maps consistent.
 */
class RECALLPHYSICSMODULE_API FRecallPhysicsBodyTracker
{
public:
	FRecallPhysicsBodyTracker() = default;
	// Body refs own unique state (overrides), so the tracker is move-only in spirit; nothing needs to copy it.
	FRecallPhysicsBodyTracker(const FRecallPhysicsBodyTracker&) = delete;
	FRecallPhysicsBodyTracker& operator=(const FRecallPhysicsBodyTracker&) = delete;

	//----------------------------------------------------------------------//
	// Handles
	//----------------------------------------------------------------------//

	/**
	 * Hands out the next free body handle. Serial numbers count up and wrap around to 1 once the maximum is
	 * reached, skipping serials that are still in use, so the BodyID space is never exhausted by churn alone.
	 * Returns an invalid handle if every serial is in use.
	 */
	FRecallPhysicsBodyHandle AllocateHandle();

	/**
	 * The last serial handed out by AllocateHandle. It is part of the snapshot, so allocation is a pure function
	 * of the restored state (deterministic for rollback).
	 */
	uint32 GetSerialNumberGenerator() const { return SerialNumberGenerator; }
	void ResetSerialNumberGenerator() { SerialNumberGenerator = 0; }

	/**
	 * Highest serial number that can be handed out. The serial number is used as the Jolt BodyID, and Jolt only
	 * accepts BodyID indices below its MaxBodies, so this must be MaxBodies - 1. 0 means unbounded.
	 */
	uint32 GetMaxSerialNumber() const { return MaxSerialNumber; }
	void SetMaxSerialNumber(const uint32 InMaxSerialNumber) { MaxSerialNumber = InMaxSerialNumber; }

	//----------------------------------------------------------------------//
	// Bodies
	//----------------------------------------------------------------------//

	/**
	 * Create a body and register it. Uses Handle when it is valid (snapshot restore), allocates one otherwise.
	 * Returns the body handle, or an invalid handle if every serial number is in use.
	 */
	FRecallPhysicsBodyHandle CreateBody(IRecallPhysicsBodyOps& Ops, const FMassEntityHandle& Entity, const FInstancedStruct& Shape,
		const FJPRPhysicsBodyParameters& Params, bool bRestoreBody = true, FRecallPhysicsBodyHandle Handle = FRecallPhysicsBodyHandle());

	/**
	 * Unregister and release the Jolt object of a body. Does nothing if the handle is unknown.
	 * Constraints attached to the body are removed first (Jolt keeps raw pointers to the bodies of its constraints).
	 * Handle may be the key of a body map entry (callers iterate the map), which is destroyed with the entry:
	 * the implementation must not read it after removing the entry.
	 */
	void ReleaseBody(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle);

	/**
	 * Same result as calling ReleaseBody for each handle, in order, but much cheaper for many bodies: the constraints
	 * are scanned once, and the Jolt bodies are removed/destroyed in one batched call. Unknown, invalid and duplicate
	 * handles are ignored. Handles must not be keys of the body map (copy them first).
	 */
	void ReleaseBodies(IRecallPhysicsBodyOps& Ops, TConstArrayView<FRecallPhysicsBodyHandle> Handles);

	/** Remove every constraint, then release every body. */
	void ReleaseAll(IRecallPhysicsBodyOps& Ops);

	const FRecallPhysicsBodyRef* FindBodyRef(const FRecallPhysicsBodyHandle& Handle) const { return BodyRefMap.Find(Handle); }
	FRecallPhysicsBodyRef* FindBodyRef(const FRecallPhysicsBodyHandle& Handle) { return BodyRefMap.Find(Handle); }

	/** The handle of the body whose Jolt BodyID is BodyID, or nullptr. */
	const FRecallPhysicsBodyHandle* FindHandle(const uint32 BodyID) const { return BodyHandleMap.Find(BodyID); }

	const TMap<FRecallPhysicsBodyHandle, FRecallPhysicsBodyRef>& GetBodyRefMap() const { return BodyRefMap; }
	const TMap<uint32, FRecallPhysicsBodyHandle>& GetBodyHandleMap() const { return BodyHandleMap; }

	TArray<FRecallPhysicsBodyHandle> GetHandlesSortedBySerialNumber() const;

	//----------------------------------------------------------------------//
	// Constraints
	//----------------------------------------------------------------------//

	/**
	 * Create a fixed constraint between two tracked bodies (active only if both bodies are enabled) and track it.
	 * Returns false, tracking nothing, if a body is unknown or the backend refused the constraint.
	 */
	bool AddConstraint(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2);

	/** Remove the constraint between two bodies. It must be tracked. */
	void RemoveConstraint(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2);

	const TSet<FRecallPhysicsConstrainHandle>& GetConstrainRefs() const { return ConstrainRefs; }

	//----------------------------------------------------------------------//
	// Overrides (part of the snapshot)
	//----------------------------------------------------------------------//

	void SetLayerOverride(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle, uint16 Layer);
	void ClearLayerOverride(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle);
	bool HasLayerOverride(const FRecallPhysicsBodyHandle& Handle) const;

	/** Does nothing for static bodies, unless their parameters allow them to become dynamic or kinematic. */
	void SetMotionType(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle, EJPRPhysicsMotionType MotionType,
		EJPRPhysicsActivation ActivationMode = EJPRPhysicsActivation::Activate);
	void ResetMotionType(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle);

	//----------------------------------------------------------------------//
	// Snapshots
	//----------------------------------------------------------------------//

	/** OutSnapshot is overwritten. Give it a snapshot that is not needed anymore, so its memory is reused. */
	void Save(IRecallPhysicsBodyOps& Ops, FRecallPhysicsSnapshot& OutSnapshot) const;
	void Restore(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsSnapshot& InSnapshot);

private:
	void CreateBody(IRecallPhysicsBodyOps& Ops, const FMassEntityHandle& Entity, const FInstancedStruct& Shape, const FConstSharedStruct& SharedShape,
		const FJPRPhysicsBodyParameters& Params, bool bRestoreBody, const FRecallPhysicsBodyHandle& Handle);
	void RegisterBody(const FRecallPhysicsBodyHandle& Handle, FRecallPhysicsBodyRef&& BodyRef);
	void AddConstrainRef(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2);
	void RemoveConstrainRef(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2);
	/** Remove (backend and tracking) every constraint attached to one of the bodies. */
	void RemoveAttachedConstraints(IRecallPhysicsBodyOps& Ops, TFunctionRef<bool(const FRecallPhysicsBodyHandle&)> IsReleased);

	const TArray<TSharedPtr<FJPRPhysicsBody>>& GetBodiesSortedBySerialNumber() const;
	void ResetSortedBodies();

	uint32 SerialNumberGenerator{ 0 };
	uint32 MaxSerialNumber{ 0 };

	TMap<FRecallPhysicsBodyHandle, FRecallPhysicsBodyRef> BodyRefMap;
	TMap<uint32, FRecallPhysicsBodyHandle> BodyHandleMap;
	TSet<FRecallPhysicsConstrainHandle> ConstrainRefs;

	/** Built from BodyRefMap when it is needed, empty after a body was added or removed. */
	mutable TArray<TSharedPtr<FJPRPhysicsBody>> SortedBodies;

	uint32 LastRestoreID{ 0 };
};
