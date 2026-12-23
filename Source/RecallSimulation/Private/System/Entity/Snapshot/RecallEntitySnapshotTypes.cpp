// Copyright (C) 2024 Van de Walle Bastien
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
// http://www.apache.org/licenses/LICENSE-2.0


#include "System/Entity/Snapshot/RecallEntitySnapshotTypes.h"

void FRecallArchetypeCompositionSnapshot::Set(const FMassArchetypeCompositionDescriptor& Composition)
{
	FragmentTypes.Reset();
	TagTypes.Reset();
	ChunkFragmentTypes.Reset();
	SharedFragmentTypes.Reset();
	ConstSharedFragmentTypes.Reset();

	const FMassElementBitSet& Elements = Composition.GetElementsBitSet();

	const FMassFragmentBitSet Fragments = Elements.Get<FMassFragmentBitSet>();
	for (auto It = Fragments.GetIndexIterator(); It; ++It)
	{
		FragmentTypes.Add(Fragments.GetTypeAtIndex(*It));
	}
	const FMassTagBitSet Tags = Elements.Get<FMassTagBitSet>();
	for (auto It = Tags.GetIndexIterator(); It; ++It)
	{
		TagTypes.Add(Tags.GetTypeAtIndex(*It));
	}
	const FMassChunkFragmentBitSet ChunkFragments = Elements.Get<FMassChunkFragmentBitSet>();
	for (auto It = ChunkFragments.GetIndexIterator(); It; ++It)
	{
		ChunkFragmentTypes.Add(ChunkFragments.GetTypeAtIndex(*It));
	}
	const FMassSharedFragmentBitSet SharedFragments = Elements.Get<FMassSharedFragmentBitSet>();
	for (auto It = SharedFragments.GetIndexIterator(); It; ++It)
	{
		SharedFragmentTypes.Add(SharedFragments.GetTypeAtIndex(*It));
	}
	const FMassConstSharedFragmentBitSet ConstSharedFragments = Elements.Get<FMassConstSharedFragmentBitSet>();
	for (auto It = ConstSharedFragments.GetIndexIterator(); It; ++It)
	{
		ConstSharedFragmentTypes.Add(ConstSharedFragments.GetTypeAtIndex(*It));
	}
}

FMassArchetypeCompositionDescriptor FRecallArchetypeCompositionSnapshot::Get() const
{
	FMassArchetypeCompositionDescriptor Composition;

	for (const auto& FragmentType : FragmentTypes)
	{
		Composition.Add(FragmentType);
	}
	for (const auto& TagType : TagTypes)
	{
		Composition.Add(TagType);
	}
	for (const auto& ChunkFragmentType : ChunkFragmentTypes)
	{
		Composition.Add(ChunkFragmentType);
	}
	for (const auto& SharedFragmentType : SharedFragmentTypes)
	{
		Composition.Add(SharedFragmentType);
	}
	for (const auto& ConstSharedFragmentType : ConstSharedFragmentTypes)
	{
		Composition.Add(ConstSharedFragmentType);
	}

	return Composition;
}
