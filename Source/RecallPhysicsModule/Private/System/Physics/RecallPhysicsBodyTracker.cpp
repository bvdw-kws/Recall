// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "System/Physics/RecallPhysicsBodyTracker.h"

#include "Algo/Sort.h"
#include "Async/ParallelFor.h"
#include "Physics/JPRPhysicsLayerDataAsset.h"
#include "System/Physics/RecallPhysicsSnapshot.h"

DEFINE_LOG_CATEGORY_STATIC(LogRecallPhysicsBodyTracker, Log, All);

namespace Recall::Physics::Private
{
	void TakeBodySnapshot(const FRecallPhysicsBodyHandle& Handle, const FRecallPhysicsBodyRef& BodyRef, FJPRPhysicsBodySnapshot& OutSnapshot)
	{
		// Every member has to be written, the snapshot still has the values of another body.
		OutSnapshot.Handle = Handle;
		OutSnapshot.bEnabled = !ensure(BodyRef.Body.IsValid()) || BodyRef.Body->IsEnabled();
		OutSnapshot.Entity = BodyRef.Entity;
		OutSnapshot.Shape = BodyRef.Shape;
		OutSnapshot.Params = BodyRef.Params;
		OutSnapshot.bUseLayerOverride = BodyRef.LayerOverride.IsValid();
		OutSnapshot.LayerOverride = OutSnapshot.bUseLayerOverride ? *BodyRef.LayerOverride : 0;
		OutSnapshot.bUseMotionTypeOverride = BodyRef.MotionTypeOverride.IsValid();
		OutSnapshot.MotionTypeOverride = OutSnapshot.bUseMotionTypeOverride ? *BodyRef.MotionTypeOverride : EJPRPhysicsMotionType::MAX;
	}

	/** True when the body does not have to be created again to restore the snapshot. */
	bool IsSameBody(const FRecallPhysicsBodyRef& BodyRef, const FJPRPhysicsBodySnapshot& Snapshot)
	{
		const UScriptStruct* ShapeType = BodyRef.Shape.GetScriptStruct();
		if (ShapeType != Snapshot.Shape.GetScriptStruct())
		{
			return false;
		}

		// The usual case, the snapshot was taken from this body: comparing the content is slow.
		if (ShapeType != nullptr && BodyRef.Shape.GetMemory() == Snapshot.Shape.GetMemory())
		{
			return true;
		}

		return (ShapeType == nullptr || ShapeType->CompareScriptStruct(BodyRef.Shape.GetMemory(), Snapshot.Shape.GetMemory(), PPF_None))
			&& BodyRef.Params == Snapshot.Params;
	}
}

FRecallPhysicsBodyHandle FRecallPhysicsBodyTracker::AllocateHandle()
{
	if (MaxSerialNumber == 0)
	{
		return FRecallPhysicsBodyHandle{ ++SerialNumberGenerator };
	}

	// At most one full lap of the serial space. The generator only moves forward and wraps, so it
	// stays a pure function of the snapshotted state.
	for (uint32 Attempt = 0; Attempt < MaxSerialNumber; ++Attempt)
	{
		SerialNumberGenerator = SerialNumberGenerator >= MaxSerialNumber ? 1 : SerialNumberGenerator + 1;
		if (!BodyHandleMap.Contains(SerialNumberGenerator))
		{
			return FRecallPhysicsBodyHandle{ SerialNumberGenerator };
		}
	}

	return FRecallPhysicsBodyHandle{};
}

void FRecallPhysicsBodyTracker::RegisterBody(const FRecallPhysicsBodyHandle& Handle, FRecallPhysicsBodyRef&& BodyRef)
{
	BodyRefMap.Add(Handle, MoveTemp(BodyRef));
	BodyHandleMap.Add(Handle.SerialNumber, Handle);
	ResetSortedBodies();
}

void FRecallPhysicsBodyTracker::ResetSortedBodies()
{
	SortedBodies.Reset();
}

void FRecallPhysicsBodyTracker::CreateBody(IRecallPhysicsBodyOps& Ops, const FMassEntityHandle& Entity, const FInstancedStruct& Shape,
	const FConstSharedStruct& SharedShape, const FJPRPhysicsBodyParameters& Params, const bool bRestoreBody, const FRecallPhysicsBodyHandle& Handle)
{
	// Registered whatever the outcome, so a body Jolt refused still frees its handle on release.
	TSharedPtr<FJPRPhysicsBody> Body = Ops.CreateBody(Handle.SerialNumber, Shape, Params);
	RegisterBody(Handle, FRecallPhysicsBodyRef{ Entity, MoveTemp(Body), SharedShape, Params, bRestoreBody });
}

FRecallPhysicsBodyHandle FRecallPhysicsBodyTracker::CreateBody(IRecallPhysicsBodyOps& Ops, const FMassEntityHandle& Entity,
	const FInstancedStruct& Shape, const FJPRPhysicsBodyParameters& Params, const bool bRestoreBody, FRecallPhysicsBodyHandle Handle)
{
	if (!Handle.IsValid())
	{
		Handle = AllocateHandle();
		if (!Handle.IsValid())
		{
			return Handle;
		}
	}

	CreateBody(Ops, Entity, Shape, FConstSharedStruct::Make(Shape.GetScriptStruct(), Shape.GetMemory()), Params, bRestoreBody, Handle);
	return Handle;
}

void FRecallPhysicsBodyTracker::RemoveAttachedConstraints(IRecallPhysicsBodyOps& Ops, const TFunctionRef<bool(const FRecallPhysicsBodyHandle&)> IsReleased)
{
	// Constraints must go before the bodies: Jolt's constraints point at the bodies they connect.
	TArray<FRecallPhysicsConstrainHandle> AttachedConstrains;
	for (const FRecallPhysicsConstrainHandle& ConstrainRef : ConstrainRefs)
	{
		if (IsReleased(ConstrainRef.Body1) || IsReleased(ConstrainRef.Body2))
		{
			AttachedConstrains.Add(ConstrainRef);
		}
	}
	for (const FRecallPhysicsConstrainHandle& ConstrainRef : AttachedConstrains)
	{
		RemoveConstraint(Ops, ConstrainRef.Body1, ConstrainRef.Body2);
	}
}
void FRecallPhysicsBodyTracker::ReleaseBody(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle)
{
	if (!BodyRefMap.Contains(Handle))
	{
		return;
	}

	RemoveAttachedConstraints(Ops, [&Handle](const FRecallPhysicsBodyHandle& BodyHandle) { return BodyHandle == Handle; });

	// Keyed like RegisterBody does. The body's own ID is unset when Jolt refused to create it.
	// This must stay before the BodyRefMap removal: callers may pass the key of BodyRefMap itself (e.g. while iterating
	// it), which is destroyed along with its entry, so Handle must not be read once the entry is removed.
	BodyHandleMap.Remove(Handle.SerialNumber);
	ResetSortedBodies();

	FRecallPhysicsBodyRef BodyRef;
	if (BodyRefMap.RemoveAndCopyValue(Handle, BodyRef))
	{
		if (ensure(BodyRef.Body.IsValid()))
		{
			BodyRef.Body->ReleasePhysicsObject();
		}
	}
}

void FRecallPhysicsBodyTracker::ReleaseBodies(IRecallPhysicsBodyOps& Ops, const TConstArrayView<FRecallPhysicsBodyHandle> Handles)
{
	TSet<FRecallPhysicsBodyHandle> HandleSet;
	HandleSet.Reserve(Handles.Num());
	TArray<FRecallPhysicsBodyHandle> HandlesToRelease;
	HandlesToRelease.Reserve(Handles.Num());

	for (const FRecallPhysicsBodyHandle& Handle : Handles)
	{
		bool bAlreadyInSet = false;
		if (Handle.IsValid() && BodyRefMap.Contains(Handle))
		{
			HandleSet.Add(Handle, &bAlreadyInSet);
			if (!bAlreadyInSet)
			{
				HandlesToRelease.Add(Handle);
			}
		}
	}

	if (HandlesToRelease.IsEmpty())
	{
		return;
	}

	// One pass over all constraints instead of one pass per released body.
	if (!ConstrainRefs.IsEmpty())
	{
		RemoveAttachedConstraints(Ops, [&HandleSet](const FRecallPhysicsBodyHandle& BodyHandle) { return HandleSet.Contains(BodyHandle); });
	}

	ResetSortedBodies();

	TArray<uint32> AddedBodyIDs;
	TArray<uint32> BodyIDs;
	AddedBodyIDs.Reserve(HandlesToRelease.Num());
	BodyIDs.Reserve(HandlesToRelease.Num());

	for (const FRecallPhysicsBodyHandle& Handle : HandlesToRelease)
	{
		BodyHandleMap.Remove(Handle.SerialNumber);

		FRecallPhysicsBodyRef BodyRef;
		if (!BodyRefMap.RemoveAndCopyValue(Handle, BodyRef) || !ensure(BodyRef.Body.IsValid()))
		{
			continue;
		}

		uint32 BodyID = FJPRPhysicsBody::InvalidBodyID;
		bool bWasAdded = false;
		if (!BodyRef.Body->DetachForBatchRelease(BodyID, bWasAdded))
		{
			// Bodies owning more Jolt state than a single body (characters, vehicles) release themselves.
			BodyRef.Body->ReleasePhysicsObject();
			continue;
		}

		if (BodyID == FJPRPhysicsBody::InvalidBodyID)
		{
			continue;
		}

		BodyIDs.Add(BodyID);
		if (bWasAdded)
		{
			AddedBodyIDs.Add(BodyID);
		}
	}

	// Sorted so the Jolt calls do not depend on the order the caller gathered the handles in.
	AddedBodyIDs.Sort();
	BodyIDs.Sort();
	if (BodyIDs.Num() > 0)
	{
		Ops.RemoveAndDestroyBodies(AddedBodyIDs, BodyIDs);
	}
}

void FRecallPhysicsBodyTracker::ReleaseAll(IRecallPhysicsBodyOps& Ops)
{
	const TArray<FRecallPhysicsConstrainHandle> AllConstrains = ConstrainRefs.Array();
	for (const FRecallPhysicsConstrainHandle& ConstrainRef : AllConstrains)
	{
		RemoveConstraint(Ops, ConstrainRef.Body1, ConstrainRef.Body2);
	}
	check(ConstrainRefs.IsEmpty());

	for (auto It = BodyRefMap.CreateConstIterator(); It; ++It)
	{
		ReleaseBody(Ops, It.Key());
	}
	check(BodyHandleMap.IsEmpty());
	check(BodyRefMap.IsEmpty());
}

bool FRecallPhysicsBodyTracker::AddConstraint(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2)
{
	const FRecallPhysicsBodyRef* BodyRef1 = BodyRefMap.Find(Handle1);
	const FRecallPhysicsBodyRef* BodyRef2 = BodyRefMap.Find(Handle2);
	if (BodyRef1 == nullptr || BodyRef2 == nullptr || !BodyRef1->Body.IsValid() || !BodyRef2->Body.IsValid())
	{
		return false;
	}

	const bool bActivate = BodyRef1->Body->IsEnabled() && BodyRef2->Body->IsEnabled();
	if (!Ops.CreateConstraint(BodyRef1->Body->GetBodyID(), BodyRef2->Body->GetBodyID(), bActivate))
	{
		return false;
	}

	AddConstrainRef(Handle1, Handle2);
	return true;
}

void FRecallPhysicsBodyTracker::RemoveConstraint(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2)
{
	Ops.RemoveConstraints(Handle1.SerialNumber, Handle2.SerialNumber);
	RemoveConstrainRef(Handle1, Handle2);
}

void FRecallPhysicsBodyTracker::AddConstrainRef(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2)
{
	const FRecallPhysicsConstrainHandle NewHandle(Handle1, Handle2);
	check(!ConstrainRefs.Contains(NewHandle));
	ConstrainRefs.Add(NewHandle);
}

void FRecallPhysicsBodyTracker::RemoveConstrainRef(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2)
{
	const FRecallPhysicsConstrainHandle Handle(Handle1, Handle2);
	check(ConstrainRefs.Contains(Handle));
	ConstrainRefs.Remove(Handle);
}

void FRecallPhysicsBodyTracker::SetLayerOverride(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle, const uint16 Layer)
{
	FRecallPhysicsBodyRef* BodyRef = BodyRefMap.Find(Handle);
	if (BodyRef == nullptr || (BodyRef->LayerOverride.IsValid() && *BodyRef->LayerOverride == Layer))
	{
		return;
	}

	BodyRef->LayerOverride = MakeUnique<uint16>(Layer);
	if (BodyRef->Body.IsValid())
	{
		Ops.SetBodyObjectLayer(BodyRef->Body->GetBodyID(), Layer);
	}
}

void FRecallPhysicsBodyTracker::ClearLayerOverride(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle)
{
	FRecallPhysicsBodyRef* BodyRef = BodyRefMap.Find(Handle);
	if (BodyRef == nullptr || !BodyRef->LayerOverride.IsValid())
	{
		return;
	}

	BodyRef->LayerOverride.Reset();
	if (BodyRef->Body.IsValid())
	{
		const int32 Layer = UJPRPhysicsLayerDataAsset::GetLayerIndex(BodyRef->Params.Layer);
		Ops.SetBodyObjectLayer(BodyRef->Body->GetBodyID(), Layer);
	}
}

bool FRecallPhysicsBodyTracker::HasLayerOverride(const FRecallPhysicsBodyHandle& Handle) const
{
	const FRecallPhysicsBodyRef* BodyRef = BodyRefMap.Find(Handle);
	return BodyRef != nullptr && BodyRef->LayerOverride.IsValid();
}

void FRecallPhysicsBodyTracker::SetMotionType(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle,
	const EJPRPhysicsMotionType MotionType, const EJPRPhysicsActivation ActivationMode)
{
	FRecallPhysicsBodyRef* BodyRef = BodyRefMap.Find(Handle);
	if (BodyRef == nullptr || !BodyRef->Body.IsValid())
	{
		return;
	}

	const uint32 BodyID = BodyRef->Body->GetBodyID();
	const EJPRPhysicsMotionType CurrentMotionType = Ops.GetBodyMotionType(BodyID);

	// Static bodies keep their motion type unless they are allowed to change it.
	if (CurrentMotionType == EJPRPhysicsMotionType::Static && !BodyRef->Params.bAllowDynamicOrKinematic)
	{
		return;
	}
	if (CurrentMotionType == MotionType)
	{
		return;
	}

	if (MotionType == BodyRef->Params.MotionType) // Default
	{
		BodyRef->MotionTypeOverride.Reset();
	}
	else
	{
		BodyRef->MotionTypeOverride = MakeUnique<EJPRPhysicsMotionType>(MotionType);
	}

	Ops.SetBodyMotionType(BodyID, MotionType, ActivationMode);
}

void FRecallPhysicsBodyTracker::ResetMotionType(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsBodyHandle& Handle)
{
	const FRecallPhysicsBodyRef* BodyRef = BodyRefMap.Find(Handle);
	if (BodyRef != nullptr && BodyRef->MotionTypeOverride.IsValid())
	{
		SetMotionType(Ops, Handle, BodyRef->Params.MotionType);
	}
}

TArray<FRecallPhysicsBodyHandle> FRecallPhysicsBodyTracker::GetHandlesSortedBySerialNumber() const
{
	TArray<FRecallPhysicsBodyHandle> BodyHandles;
	BodyRefMap.GenerateKeyArray(BodyHandles);
	BodyHandles.Sort([](const FRecallPhysicsBodyHandle& Left, const FRecallPhysicsBodyHandle& Right)
	{
		return Left.SerialNumber < Right.SerialNumber;
	});
	return BodyHandles;
}

const TArray<TSharedPtr<FJPRPhysicsBody>>& FRecallPhysicsBodyTracker::GetBodiesSortedBySerialNumber() const
{
	if (SortedBodies.IsEmpty() && !BodyRefMap.IsEmpty())
	{
		TArray<TPair<uint32, const TSharedPtr<FJPRPhysicsBody>*>> Bodies;
		Bodies.Reserve(BodyRefMap.Num());
		for (const TPair<FRecallPhysicsBodyHandle, FRecallPhysicsBodyRef>& BodyRefPair : BodyRefMap)
		{
			Bodies.Emplace(BodyRefPair.Key.SerialNumber, &BodyRefPair.Value.Body);
		}
		Algo::SortBy(Bodies, [](const TPair<uint32, const TSharedPtr<FJPRPhysicsBody>*>& Body) { return Body.Key; });

		SortedBodies.Reserve(Bodies.Num());
		for (const TPair<uint32, const TSharedPtr<FJPRPhysicsBody>*>& Body : Bodies)
		{
			SortedBodies.Add(*Body.Value);
		}
	}
	return SortedBodies;
}

void FRecallPhysicsBodyTracker::Save(IRecallPhysicsBodyOps& Ops, FRecallPhysicsSnapshot& OutSnapshot) const
{
	OutSnapshot.SerialNumberGenerator = SerialNumberGenerator;

	constexpr int32 PhysicsSaveTaskCount = 3;
	ParallelFor(PhysicsSaveTaskCount, [this, &Ops, &OutSnapshot](int32 Index)
		{
			switch (Index)
			{
			case 0: // Save State
			{
				Ops.SaveState(GetBodiesSortedBySerialNumber(), OutSnapshot.Data);
			}
			break;

			case 1: // Save Bodies
			{
				// The body snapshots of the previous save are overwritten, so their memory is reused.
				int32 BodyCount = 0;
				for (const TPair<FRecallPhysicsBodyHandle, FRecallPhysicsBodyRef>& PhysicsBodyRef : BodyRefMap)
				{
					if (!PhysicsBodyRef.Value.bRestoreBody)
					{
						continue;
					}

					if (BodyCount == OutSnapshot.Bodies.Num())
					{
						OutSnapshot.Bodies.AddDefaulted();
					}
					Recall::Physics::Private::TakeBodySnapshot(PhysicsBodyRef.Key, PhysicsBodyRef.Value, OutSnapshot.Bodies[BodyCount]);
					BodyCount++;
				}
				OutSnapshot.Bodies.SetNum(BodyCount, EAllowShrinking::No);
			}
			break;

			case 2: // Save Constrains
				OutSnapshot.Constrains = ConstrainRefs;
				break;

			default:
				unimplemented();
				break;
			}
		}
	);
}

void FRecallPhysicsBodyTracker::Restore(IRecallPhysicsBodyOps& Ops, const FRecallPhysicsSnapshot& InData)
{
	SerialNumberGenerator = InData.SerialNumberGenerator;

	TSet<FRecallPhysicsConstrainHandle> NewConstrains = InData.Constrains;
	const TSet<FRecallPhysicsConstrainHandle> OldConstrains = ConstrainRefs;

	// Keep the existing bodies that did not change, only their state is restored.
	const uint32 RestoreID = ++LastRestoreID;
	TArray<int32> BodyIndicesToCreate;
	for (int32 BodyIndex = 0; BodyIndex < InData.Bodies.Num(); ++BodyIndex)
	{
		const FJPRPhysicsBodySnapshot& BodySnapshot = InData.Bodies[BodyIndex];
		FRecallPhysicsBodyRef* BodyRef = BodyRefMap.Find(BodySnapshot.Handle);
		checkf(BodyRef == nullptr || BodyRef->bRestoreBody,
			TEXT("%hs Should not save bodies that must not be restored"), __FUNCTION__);

		if (BodyRef != nullptr && Recall::Physics::Private::IsSameBody(*BodyRef, BodySnapshot))
		{
			BodyRef->RestoreID = RestoreID;
		}
		else
		{
			BodyIndicesToCreate.Add(BodyIndex);
		}
	}

	// Bodies to destroy. They are only released after the stale constrains are gone, see below.
	TSet<FRecallPhysicsBodyHandle> ReleasedHandles;
	TArray<FRecallPhysicsBodyHandle> HandlesToRelease;
	for (const TPair<FRecallPhysicsBodyHandle, FRecallPhysicsBodyRef>& BodyRefPair : BodyRefMap)
	{
		// No need to take care of static bodies since they are not saved.
		if (BodyRefPair.Value.bRestoreBody && BodyRefPair.Value.RestoreID != RestoreID)
		{
			HandlesToRelease.Add(BodyRefPair.Key);
			ReleasedHandles.Add(BodyRefPair.Key);
		}
	}

	// Release deprecated constrains. The Jolt constraint has to be removed as well, not only our reference, and
	// before the bodies it connects are destroyed.
	for (const FRecallPhysicsConstrainHandle& ConstrainRef : OldConstrains)
	{
		if (NewConstrains.Contains(ConstrainRef))
		{
			if (!ReleasedHandles.Contains(ConstrainRef.Body1) && !ReleasedHandles.Contains(ConstrainRef.Body2))
			{
				NewConstrains.Remove(ConstrainRef);
				continue;
			}
		}

		RemoveConstraint(Ops, ConstrainRef.Body1, ConstrainRef.Body2);
	}

	for (const FRecallPhysicsBodyHandle& HandleToRelease : HandlesToRelease)
	{
		ReleaseBody(Ops, HandleToRelease);
	}

	// Create non-existing bodies
	for (const int32 BodyIndex : BodyIndicesToCreate)
	{
		const FJPRPhysicsBodySnapshot& BodySnapshot = InData.Bodies[BodyIndex];
		check(BodySnapshot.Handle.IsValid());

		FInstancedStruct Shape;
		Shape.InitializeAs(BodySnapshot.Shape.GetScriptStruct(), BodySnapshot.Shape.GetMemory());

		// Bodies of static entities are never saved, so every restored body is restorable.
		CreateBody(Ops, BodySnapshot.Entity, Shape, BodySnapshot.Shape, BodySnapshot.Params, /*bRestoreBody*/ true, BodySnapshot.Handle);
		BodyRefMap.FindChecked(BodySnapshot.Handle).RestoreID = RestoreID;
	}

	// Re-apply body settings
	for (const FJPRPhysicsBodySnapshot& BodySnapshot : InData.Bodies)
	{
		const FRecallPhysicsBodyHandle& Handle = BodySnapshot.Handle;

		const FRecallPhysicsBodyRef& BodyRef = BodyRefMap.FindChecked(Handle);
		const TSharedPtr<FJPRPhysicsBody>& Body = BodyRef.Body;
		check(Body.IsValid());

		if (BodySnapshot.bEnabled)
		{
			Body->Activate();
		}
		else
		{
			Body->Desactivate();
		}

		if (BodySnapshot.bUseLayerOverride)
		{
			SetLayerOverride(Ops, Handle, BodySnapshot.LayerOverride);
		}
		else if (BodyRef.LayerOverride.IsValid())
		{
			ClearLayerOverride(Ops, Handle);
		}

		if (BodySnapshot.bUseMotionTypeOverride)
		{
			SetMotionType(Ops, Handle, BodySnapshot.MotionTypeOverride);
		}
		else if (BodyRef.MotionTypeOverride.IsValid())
		{
			ResetMotionType(Ops, Handle);
		}
	}

	// Create new constrains
	for (const FRecallPhysicsConstrainHandle& ConstrainSnapshot : NewConstrains)
	{
		if (!AddConstraint(Ops, ConstrainSnapshot.Body1, ConstrainSnapshot.Body2))
		{
			UE_LOG(LogRecallPhysicsBodyTracker, Warning, TEXT("%hs Failed to restore the constraint between Body<%u> and Body<%u>"),
				__FUNCTION__, ConstrainSnapshot.Body1.SerialNumber, ConstrainSnapshot.Body2.SerialNumber);
		}
	}

	Ops.RestoreState(InData.Data, GetBodiesSortedBySerialNumber());
}
