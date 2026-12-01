// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "System/Interface/RecallSimulationReactSystemInterface.h"
#include "System/Synchronization/RecallSynchronizationInterface.h"
#include "System/Synchronization/RecallRollbackController.h"
#include "Utility/Rollback/RecallDebugRollbackManager.h"
#include "Utility/Rollback/RecallRollbackConfig.h"

#include "RecallRollbackSubsystem.generated.h"

/*
* Handle rollback and synchronization of our simulation between players.
* Connects the rollback controller, which decides when to rollback, to the simulation.
* Only the main world subsystem is used.
*/
UCLASS()
class RECALLONLINE_API URecallRollbackSubsystem :
	public UWorldSubsystem, 
	public IRecallSimulationReactSystemInterface,
	public IRecallSynchronizationInterface,
	public IRecallRollbackSimulation
{
	GENERATED_BODY()

	URecallRollbackSubsystem();

public:
	// UWorldSubsystem implementation Begin
	virtual void Initialize(FSubsystemCollectionBase& Collection) override final;
	virtual void Deinitialize() override final;
	// UWorldSubsystem implementation End

	// IRecallSynchronizationInterface implementation Begin
	virtual bool IsRollbackEnabled() const override final;
	virtual uint32 GetLastSyncedFrame() const override final;
	virtual int32 GetRollbackFrameCount() const override final;
	virtual bool ShouldNetPause() const override final;

	virtual void ForceLastSyncedFrame(uint32 Frame) override final;
	virtual void ResetSyncedFrame(uint32 Frame) override final;

	virtual void SetPauseRollback(bool bPause) override final;
	virtual bool IsDuringRollback() const override final { return Controller.IsReplaying(); }

	virtual void SetConfirmFrame(uint32 InConfirmFrame) override final;
	virtual uint32 GetConfirmFrame() const override final;

	virtual bool SaveLastSyncedSnapshot(TArray<uint8>& OutSnapshotMemory) const override final;
	virtual void LoadLastSyncedSnapshot(const TArray<uint8>& SnapshotMemory) const override final;
	// IRecallSynchronizationInterface implementation End

	// IRecallSimulationReactSystemInterface implementation Begin
	virtual void Reset() override final;
	virtual void Save(const FRecallSnapshotContext& Context, FInstancedStruct& OutSnapshot) override final;
	virtual void Restore(const FRecallSnapshotContext& Context, const FInstancedStruct& InSnapshot) override final;
	// IRecallSimulationReactSystemInterface implementation End

	DECLARE_MULTICAST_DELEGATE(FRollbackEvent);
	FRollbackEvent OnRollbackEnd;

protected:
	UPROPERTY(VisibleAnywhere, Transient)
	bool bPauseRollback{ false };

private:
	// Configuration helper
	FRecallRollbackConfig Config;

	UPROPERTY(Transient)
	TWeakObjectPtr<class URecallSynchronizationContainerSubsystem> ContainerSystem;
	UPROPERTY(Transient)
	TWeakObjectPtr<class URecallMultiSimSubsystem> MultiSimSystem;
	UPROPERTY(Transient)
	TWeakObjectPtr<class URecallMultiSimSnapshotSubsystem> MultiSimSnapshotSystem;
	UPROPERTY(Transient)
	TWeakObjectPtr<class URecallSimulationInsightSubsystem> SimInsightSystem;

	FRecallRollbackController Controller;

#if UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT
	FRecallDebugRollbackManager DebugManager;
#endif // UE_BUILD_DEBUG || UE_BUILD_DEVELOPMENT

	// IRecallRollbackSimulation implementation Begin
	virtual FRecallSynchronizationFrameComparator CreateFrameComparator(uint32 Frame) const override final;
	virtual void SaveSnapshot(FRecallMultiSimSnapshot& OutSnapshot) override final;
	virtual bool ExecuteRollback(const FRecallRollbackRequest& Rollback, uint32 CurrentFrame) override final;
	virtual bool DebugShouldRollback() override final;
	// IRecallRollbackSimulation implementation End

	void OnFrameSync(uint32 Frame);

	bool IsPauseRollback() const;
	void UpdateNetPause(uint32 Frame);

	void DebugBeforeFrameSync(uint32 Frame);
};
