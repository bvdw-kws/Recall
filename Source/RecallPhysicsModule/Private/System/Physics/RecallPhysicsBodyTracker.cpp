// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#include "System/Physics/RecallPhysicsBodyTracker.h"

#include "Async/ParallelFor.h"
#include "Physics/JPRPhysicsLayerDataAsset.h"
#include "System/Physics/RecallPhysicsSnapshot.h"

DEFINE_LOG_CATEGORY_STATIC(LogRecallPhysicsBodyTracker, Log, All);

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

	// Registered whatever the outcome, so a body Jolt refused still frees its handle on release.
	TSharedPtr<FJPRPhysicsBody> Body = Ops.CreateBody(Handle.SerialNumber, Shape, Params);
	RegisterBody(Handle, FRecallPhysicsBodyRef{ Entity, MoveTemp(Body), Shape, Params, bRestoreBody });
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

FJPRPhysicsBodySnapshot FRecallPhysicsBodyTracker::TakeBodySnapshot(const FRecallPhysicsBodyHandle& Handle) const
{
	const FRecallPhysicsBodyRef& PhysicsBodyRef = BodyRefMap.FindChecked(Handle);

	FJPRPhysicsBodySnapshot BodySnapshot;
	BodySnapshot.Entity = PhysicsBodyRef.Entity;
	BodySnapshot.Shape = PhysicsBodyRef.Shape;
	BodySnapshot.Params = PhysicsBodyRef.Params;

	if (ensure(PhysicsBodyRef.Body.IsValid()))
	{
		BodySnapshot.bEnabled = PhysicsBodyRef.Body->IsEnabled();
	}

	if (PhysicsBodyRef.LayerOverride.IsValid())
	{
		BodySnapshot.bUseLayerOverride = true;
		BodySnapshot.LayerOverride = *PhysicsBodyRef.LayerOverride.Get();
	}

	if (PhysicsBodyRef.MotionTypeOverride.IsValid())
	{
		BodySnapshot.bUseMotionTypeOverride = true;
		BodySnapshot.MotionTypeOverride = *PhysicsBodyRef.MotionTypeOverride.Get();
	}

	return BodySnapshot;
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

TArray<TSharedPtr<FJPRPhysicsBody>> FRecallPhysicsBodyTracker::GetBodiesSortedBySerialNumber() const
{
	const TArray<FRecallPhysicsBodyHandle> BodyHandles = GetHandlesSortedBySerialNumber();

	TArray<TSharedPtr<FJPRPhysicsBody>> Bodies;
	Bodies.Reserve(BodyHandles.Num());
	for (const FRecallPhysicsBodyHandle& BodyHandle : BodyHandles)
	{
		Bodies.Add(BodyRefMap.FindChecked(BodyHandle).Body);
	}
	return Bodies;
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
				OutSnapshot.Data = Ops.SaveState(GetBodiesSortedBySerialNumber());
			}
			break;

			case 1: // Save Bodies
			{
				OutSnapshot.Bodies.Reserve(BodyRefMap.Num());

				for (const TPair<FRecallPhysicsBodyHandle, FRecallPhysicsBodyRef>& PhysicsBodyRef : BodyRefMap)
				{
					if (!PhysicsBodyRef.Value.bRestoreBody)
					{
						continue;
					}

					const FJPRPhysicsBodySnapshot BodySnapshot = TakeBodySnapshot(PhysicsBodyRef.Key);
					OutSnapshot.Bodies.Add(PhysicsBodyRef.Key, BodySnapshot);
				}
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

	TSet<FRecallPhysicsBodyHandle> NewHandles;
	InData.Bodies.GetKeys(NewHandles);

	TArray<FRecallPhysicsBodyHandle> OldHandles;
	BodyRefMap.GenerateKeyArray(OldHandles);

	// Bodies to destroy. They are only released after the stale constrains are gone, see below.
	TSet<FRecallPhysicsBodyHandle> ReleasedHandles;
	TArray<FRecallPhysicsBodyHandle> HandlesToRelease;

	for (const FRecallPhysicsBodyHandle& OldHandle : OldHandles)
	{
		// No need to take care of static bodies since they are not saved.
		const FRecallPhysicsBodyRef& OldBodyRef = BodyRefMap[OldHandle];
		if (!OldBodyRef.bRestoreBody)
		{
			checkf(!NewHandles.Contains(OldHandle),
				TEXT("%hs Should not save bodies that must not be restored"), __FUNCTION__);
			continue;
		}

		// Keep existing bodies so they can be restored.
		if (NewHandles.Contains(OldHandle))
		{
			const FJPRPhysicsBodySnapshot& NewBodySnapshot = InData.Bodies[OldHandle];
			if (NewBodySnapshot.Shape == OldBodyRef.Shape && NewBodySnapshot.Params == OldBodyRef.Params)
			{
				NewHandles.Remove(OldHandle);
				continue;
			}
		}

		// Destroy non-existing bodies
		HandlesToRelease.Add(OldHandle);
		ReleasedHandles.Add(OldHandle);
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
	for (const FRecallPhysicsBodyHandle& NewHandle : NewHandles)
	{
		check(NewHandle.IsValid());
		const FJPRPhysicsBodySnapshot& BodySnapshot = InData.Bodies[NewHandle];
		// Bodies of static entities are never saved, so every restored body is restorable.
		CreateBody(Ops, BodySnapshot.Entity, BodySnapshot.Shape, BodySnapshot.Params, /*bRestoreBody*/ true, NewHandle);
	}

	// Re-apply body settings
	for (const TPair<FRecallPhysicsBodyHandle, FJPRPhysicsBodySnapshot>& RestorePair : InData.Bodies)
	{
		const FRecallPhysicsBodyHandle& Handle = RestorePair.Key;

		const FRecallPhysicsBodyRef& BodyRef = BodyRefMap.FindChecked(Handle);
		const TSharedPtr<FJPRPhysicsBody>& Body = BodyRef.Body;
		check(Body.IsValid());

		const FJPRPhysicsBodySnapshot& BodySnapshot = RestorePair.Value;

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
