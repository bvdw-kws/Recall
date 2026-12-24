// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "RecallTestPhysicsWorld.h"
#include "System/Physics/RecallPhysicsBodyTracker.h"
#include "System/Physics/RecallPhysicsSnapshot.h"

namespace RecallTestPhysics
{
	/**
	 * The production FRecallPhysicsBodyTracker (all the body, constraint and snapshot logic of URecallPhysicsSubsystem)
	 * on a standalone Jolt world. This class is only the Jolt backend (IRecallPhysicsBodyOps) plus test helpers:
	 * it does not re-implement any of the subsystem logic.
	 */
	class FRecallTestPhysicsSimulation final : public IRecallPhysicsBodyOps
	{
	public:
		explicit FRecallTestPhysicsSimulation(const JPH::uint MaxBodies = 16384)
			: World(MaxBodies)
		{
			World.AddFloor();
			Tracker.SetMaxSerialNumber(MaxBodies - 1);
		}

		FRecallTestPhysicsWorld World;
		FRecallPhysicsBodyTracker Tracker;

		/** Number of bodies that could not be created (no free serial number, or Jolt refused the BodyID). */
		int32 NumFailedSpawns = 0;
		/** Serial of the first body Jolt refused to create, 0 if none. */
		uint32 FirstFailedSerial = 0;

		// ---- Tracker shortcuts ----------------------------------------------------------------------

		/** Creates an enabled sphere at Position, the way an entity body is created then enabled by its constructor. */
		FRecallPhysicsBodyHandle SpawnBody(const FVector3f& Position, const FInstancedStruct& Shape = FInstancedStruct())
		{
			const FRecallPhysicsBodyHandle Handle = Tracker.CreateBody(*this, FMassEntityHandle(), Shape, FJPRPhysicsBodyParameters());
			if (!Handle.IsValid())
			{
				++NumFailedSpawns;
				return Handle;
			}

			const TSharedPtr<FJPRPhysicsBody>& Body = Tracker.FindBodyRef(Handle)->Body;
			if (Body.IsValid() && World.HasBody(Body->GetBodyID()))
			{
				World.Bodies().SetPosition(JPH::BodyID(Body->GetBodyID()), JPH::RVec3(Position.X, Position.Y, Position.Z), JPH::EActivation::DontActivate);
				Body->Activate();
			}
			return Handle;
		}

		void ReleaseBody(const FRecallPhysicsBodyHandle& Handle) { Tracker.ReleaseBody(*this, Handle); }
		void ReleaseBodies(TConstArrayView<FRecallPhysicsBodyHandle> Handles) { Tracker.ReleaseBodies(*this, Handles); }
		void ReleaseAll() { Tracker.ReleaseAll(*this); }

		/** Returns false if the constraint could not be created. */
		bool AddConstraint(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2) { return Tracker.AddConstraint(*this, Handle1, Handle2); }
		void RemoveAllConstraints(const FRecallPhysicsBodyHandle& Handle1, const FRecallPhysicsBodyHandle& Handle2) { Tracker.RemoveConstraint(*this, Handle1, Handle2); }

		void Step(const float DeltaTime = 1.f / 60.f)
		{
			World.Step(DeltaTime);
		}

		FRecallPhysicsSnapshot Save()
		{
			FRecallPhysicsSnapshot Snapshot;
			Tracker.Save(*this, Snapshot);
			return Snapshot;
		}

		void Restore(const FRecallPhysicsSnapshot& Snapshot)
		{
			Tracker.Restore(*this, Snapshot);
		}

		TArray<FRecallPhysicsBodyHandle> GetSortedHandles() const
		{
			return Tracker.GetHandlesSortedBySerialNumber();
		}

		/** Position + linear velocity of every tracked body ordered by serial number, as raw floats. */
		TArray<float> CaptureState() const
		{
			TArray<float> State;
			for (const FRecallPhysicsBodyHandle& Handle : GetSortedHandles())
			{
				const FRecallPhysicsBodyRef& Ref = Tracker.GetBodyRefMap().FindChecked(Handle);
				const JPH::BodyID Id(Ref.Body->GetBodyID());
				const JPH::RVec3 Position = World.Bodies().GetCenterOfMassPosition(Id);
				const JPH::Vec3 Velocity = World.Bodies().GetLinearVelocity(Id);
				State.Add(static_cast<float>(Handle.SerialNumber));
				State.Add(static_cast<float>(Position.GetX()));
				State.Add(static_cast<float>(Position.GetY()));
				State.Add(static_cast<float>(Position.GetZ()));
				State.Add(Velocity.GetX());
				State.Add(Velocity.GetY());
				State.Add(Velocity.GetZ());
			}
			return State;
		}

		/**
		 * Checks that the tracker bookkeeping and Jolt agree. Returns the list of problems (empty when consistent).
		 * Safe to call even when a body claims an ID Jolt never allocated.
		 */
		TArray<FString> Validate() const
		{
			TArray<FString> Errors;

			if (Tracker.GetBodyRefMap().Num() != Tracker.GetBodyHandleMap().Num())
			{
				Errors.Add(FString::Printf(TEXT("BodyRefMap has %d entries but BodyHandleMap has %d"),
					Tracker.GetBodyRefMap().Num(), Tracker.GetBodyHandleMap().Num()));
			}

			for (const TPair<FRecallPhysicsBodyHandle, FRecallPhysicsBodyRef>& Pair : Tracker.GetBodyRefMap())
			{
				const FRecallPhysicsBodyHandle& Handle = Pair.Key;
				const FRecallPhysicsBodyRef& Ref = Pair.Value;
				if (!Ref.Body.IsValid())
				{
					Errors.Add(FString::Printf(TEXT("Body<%u> is tracked without a body object"), Handle.SerialNumber));
					continue;
				}
				if (!World.HasBody(Ref.Body->GetBodyID()))
				{
					Errors.Add(FString::Printf(TEXT("Body<%u> is tracked (BodyID 0x%08x) but Jolt does not own that body"),
						Handle.SerialNumber, Ref.Body->GetBodyID()));
				}
			}

			// Jolt has the floor plus one body per tracked body.
			const int32 ExpectedJoltBodies = Tracker.GetBodyRefMap().Num() + 1;
			if (static_cast<int32>(World.GetNumBodies()) != ExpectedJoltBodies)
			{
				Errors.Add(FString::Printf(TEXT("Jolt owns %d bodies but %d are expected (tracked + floor)"),
					static_cast<int32>(World.GetNumBodies()), ExpectedJoltBodies));
			}

			// Every tracked constraint is a live Jolt constraint, and Jolt has no other.
			if (static_cast<int32>(World.GetNumConstraints()) != Tracker.GetConstrainRefs().Num())
			{
				Errors.Add(FString::Printf(TEXT("Jolt owns %d constraints but %d are tracked"),
					static_cast<int32>(World.GetNumConstraints()), Tracker.GetConstrainRefs().Num()));
			}
			return Errors;
		}

		// ---- IRecallPhysicsBodyOps (Jolt backend) --------------------------------------------------

		virtual TSharedPtr<FJPRPhysicsBody> CreateBody(const uint32 BodyID, const FInstancedStruct& Shape, const FJPRPhysicsBodyParameters& Params) override
		{
			// Always a sphere at the origin: the shape is not under test, and SpawnBody / the restored Jolt state place it.
			TSharedPtr<FRecallTestPhysicsBody> Body = MakeShared<FRecallTestPhysicsBody>();
			if (!Body->CreateSphere(World, BodyID, JPH::RVec3::sZero()))
			{
				if (NumFailedSpawns == 0)
				{
					FirstFailedSerial = BodyID;
				}
				++NumFailedSpawns;
			}
			return Body;
		}

		virtual bool CreateConstraint(const uint32 BodyID1, const uint32 BodyID2, const bool bActivate) override
		{
			return World.CreateFixedConstraint(BodyID1, BodyID2, bActivate);
		}

		virtual void RemoveConstraints(const uint32 BodyID1, const uint32 BodyID2) override
		{
			World.RemoveFixedConstraints(BodyID1, BodyID2);
		}

		virtual void RemoveAndDestroyBodies(TConstArrayView<uint32> AddedBodyIDs, TConstArrayView<uint32> BodyIDs) override
		{
			World.RemoveAndDestroyBodies(AddedBodyIDs, BodyIDs);
		}

		virtual void SetBodyObjectLayer(const uint32 BodyID, const uint16 Layer) override
		{
			JPR::PhysicsWorld::SetBodyObjectLayer(*World.PhysicsSystem, BodyID, Layer);
		}

		virtual EJPRPhysicsMotionType GetBodyMotionType(const uint32 BodyID) const override
		{
			return JPR::PhysicsWorld::GetBodyMotionType(*World.PhysicsSystem, BodyID);
		}

		virtual void SetBodyMotionType(const uint32 BodyID, const EJPRPhysicsMotionType MotionType, const EJPRPhysicsActivation ActivationMode) override
		{
			JPR::PhysicsWorld::SetBodyMotionType(*World.PhysicsSystem, BodyID, MotionType, ActivationMode);
		}

		virtual void SaveState(const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies, TArray<uint8>& OutStateData) override
		{
			World.SaveState(Bodies, OutStateData);
		}

		virtual bool RestoreState(const TArray<uint8>& StateData, const TArray<TSharedPtr<FJPRPhysicsBody>>& Bodies) override
		{
			return World.RestoreState(StateData, Bodies);
		}
	};
}
