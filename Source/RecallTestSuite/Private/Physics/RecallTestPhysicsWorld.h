// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

// UE headers first, then Jolt (same order as JPRPhysicsSubsystem.cpp).
#include "CoreMinimal.h"
#include "Physics/JPRPhysicsBody.h"
#include "System/JPRPhysicsWorldUtils.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>

namespace RecallTestPhysics
{
	namespace Layers
	{
		constexpr JPH::ObjectLayer NonMoving = 0;
		constexpr JPH::ObjectLayer Moving = 1;
	}

	namespace BroadPhaseLayers
	{
		constexpr JPH::BroadPhaseLayer NonMoving(0);
		constexpr JPH::BroadPhaseLayer Moving(1);
		constexpr JPH::uint Count = 2;
	}

	class FObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter
	{
	public:
		virtual bool ShouldCollide(JPH::ObjectLayer InObject1, JPH::ObjectLayer InObject2) const override
		{
			switch (InObject1)
			{
			case Layers::NonMoving: return InObject2 == Layers::Moving;
			case Layers::Moving: return true;
			default: return false;
			}
		}
	};

	class FBroadPhaseLayerInterface final : public JPH::BroadPhaseLayerInterface
	{
	public:
		virtual JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::Count; }

		virtual JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer InLayer) const override
		{
			return InLayer == Layers::NonMoving ? BroadPhaseLayers::NonMoving : BroadPhaseLayers::Moving;
		}

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
		virtual const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer InLayer) const override
		{
			return InLayer == BroadPhaseLayers::NonMoving ? "NonMoving" : "Moving";
		}
#endif
	};

	class FObjectVsBroadPhaseLayerFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
	{
	public:
		virtual bool ShouldCollide(JPH::ObjectLayer InLayer1, JPH::BroadPhaseLayer InLayer2) const override
		{
			switch (InLayer1)
			{
			case Layers::NonMoving: return InLayer2 == BroadPhaseLayers::Moving;
			case Layers::Moving: return true;
			default: return false;
			}
		}
	};

	/**
	 * A standalone Jolt world built the way UJPRPhysicsSubsystem::CreatePhysicsSystem builds it, without a UWorld.
	 * MaxBodies is configurable so tests can exhaust the BodyID space quickly.
	 */
	class FRecallTestPhysicsWorld
	{
	public:
		explicit FRecallTestPhysicsWorld(const JPH::uint InMaxBodies = 16384, const int32 InNumThreads = 2)
			: MaxBodies(InMaxBodies)
		{
			JPH::RegisterDefaultAllocator();
			// The factory is a process-wide singleton. Only tear it down if we created it.
			if (JPH::Factory::sInstance == nullptr)
			{
				JPH::Factory::sInstance = new JPH::Factory();
				JPH::RegisterTypes();
				bOwnsFactory = true;
			}

			TempAllocator = MakeShareable<JPH::TempAllocator>(new JPH::TempAllocatorImpl(64 * 1024 * 1024));
			JobSystem = MakeShared<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, InNumThreads);

			BroadPhaseLayerInterface = MakeShared<FBroadPhaseLayerInterface>();
			ObjectVsBroadPhaseLayerFilter = MakeShared<FObjectVsBroadPhaseLayerFilter>();
			ObjectLayerPairFilter = MakeShared<FObjectLayerPairFilter>();

			PhysicsSystem = MakeShared<JPH::PhysicsSystem>();
			PhysicsSystem->Init(MaxBodies, /*NumBodyMutexes*/ 0, /*MaxBodyPairs*/ MaxBodies * 4, /*MaxContactConstraints*/ MaxBodies * 2,
				*BroadPhaseLayerInterface, *ObjectVsBroadPhaseLayerFilter, *ObjectLayerPairFilter);
		}

		~FRecallTestPhysicsWorld()
		{
			PhysicsSystem.Reset();
			ObjectLayerPairFilter.Reset();
			ObjectVsBroadPhaseLayerFilter.Reset();
			BroadPhaseLayerInterface.Reset();
			JobSystem.Reset();
			TempAllocator.Reset();

			if (bOwnsFactory && JPH::Factory::sInstance != nullptr)
			{
				JPH::UnregisterTypes();
				delete JPH::Factory::sInstance;
				JPH::Factory::sInstance = nullptr;
			}
		}

		FRecallTestPhysicsWorld(const FRecallTestPhysicsWorld&) = delete;
		FRecallTestPhysicsWorld& operator=(const FRecallTestPhysicsWorld&) = delete;

		JPH::uint GetMaxBodies() const { return MaxBodies; }
		JPH::BodyInterface& Bodies() const { return PhysicsSystem->GetBodyInterface(); }

		void AddFloor()
		{
			JPH::BodyCreationSettings Settings(new JPH::BoxShape(JPH::Vec3(500.f, 1.f, 500.f)), JPH::RVec3(0, -1, 0),
				JPH::Quat::sIdentity(), JPH::EMotionType::Static, Layers::NonMoving);
			Bodies().CreateAndAddBody(Settings, JPH::EActivation::DontActivate);
		}

		void Step(const float DeltaTime, const int32 CollisionSteps = 1)
		{
			PhysicsSystem->Update(DeltaTime, CollisionSteps, TempAllocator.Get(), JobSystem.Get());
		}

		/** True if Jolt really owns a body with this exact ID (safe for IDs that were never allocated). */
		bool HasBody(const uint32 BodyIDAndSequence) const
		{
			return PhysicsSystem->GetBodyLockInterfaceNoLock().TryGetBody(JPH::BodyID(BodyIDAndSequence)) != nullptr;
		}

		JPH::uint GetNumBodies() const { return PhysicsSystem->GetNumBodies(); }

		JPH::uint GetNumConstraints() const { return static_cast<JPH::uint>(PhysicsSystem->GetConstraints().size()); }

		// The same code UJPRPhysicsSubsystem runs (JPR::PhysicsWorld), on this standalone physics system.
		bool CreateFixedConstraint(const uint32 BodyID1, const uint32 BodyID2, const bool bActivate) const
		{
			return JPR::PhysicsWorld::CreateFixedConstraint(*PhysicsSystem, BodyID1, BodyID2, bActivate);
		}

		void RemoveFixedConstraints(const uint32 BodyID1, const uint32 BodyID2) const
		{
			JPR::PhysicsWorld::RemoveFixedConstraints(*PhysicsSystem, BodyID1, BodyID2);
		}

		void RemoveAndDestroyBodies(const TConstArrayView<uint32> AddedBodyIDs, const TConstArrayView<uint32> BodyIDs) const
		{
			JPR::PhysicsWorld::RemoveAndDestroyBodies(*PhysicsSystem, AddedBodyIDs, BodyIDs);
		}

		void SaveState(const TArray<TSharedPtr<FJPRPhysicsBody>>& InBodies, TArray<uint8>& OutStateData) const
		{
			JPR::PhysicsWorld::SaveState(*PhysicsSystem, InBodies, OutStateData);
		}

		bool RestoreState(const TArray<uint8>& StateData, const TArray<TSharedPtr<FJPRPhysicsBody>>& InBodies) const
		{
			return JPR::PhysicsWorld::RestoreState(*PhysicsSystem, StateData, InBodies);
		}

		TSharedPtr<JPH::PhysicsSystem> PhysicsSystem;
		TSharedPtr<JPH::TempAllocator> TempAllocator;

	private:
		JPH::uint MaxBodies;
		bool bOwnsFactory = false;

		TSharedPtr<JPH::JobSystem> JobSystem;
		TSharedPtr<JPH::BroadPhaseLayerInterface> BroadPhaseLayerInterface;
		TSharedPtr<JPH::ObjectVsBroadPhaseLayerFilter> ObjectVsBroadPhaseLayerFilter;
		TSharedPtr<JPH::ObjectLayerPairFilter> ObjectLayerPairFilter;
	};

	/** A sphere body built on the real FJPRPhysicsBody so the production creation/release code is exercised. */
	class FRecallTestPhysicsBody final : public FJPRPhysicsBody
	{
	public:
		/** Returns true if Jolt accepted the body. */
		bool CreateSphere(const FRecallTestPhysicsWorld& World, const uint32 BodyID, const JPH::RVec3& Position, const float Radius = 0.5f)
		{
			SetPhysicsSystem(World.PhysicsSystem);
			SetTempAllocator(World.TempAllocator);

			JPH::BodyCreationSettings Settings(new JPH::SphereShape(Radius), Position,
				JPH::Quat::sIdentity(), JPH::EMotionType::Dynamic, Layers::Moving);
			return CreateAndSetBody(Settings, BodyID) != nullptr;
		}
	};
}
