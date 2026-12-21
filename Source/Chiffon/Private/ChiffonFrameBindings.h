#pragma once

#include "CoreMinimal.h"

struct FChiffonFrame;
struct FChiffonFrameUpdateBudget;
class USkinnedMeshComponent;
class UChiffonDeformer;

// Game-thread cache. Body geometry and the component's current pose are read live.
struct FChiffonFrameBindings
{
	struct FGroup
	{
		TArray<FName> BoneFilter;
		TArray<int32> BodyIndices;
		TArray<FName> BodyNames;
		TArray<int32> CollisionGroups;
		TArray<uint32> Rules;
	};
	// Inspection supplies a sink for shape labels and uses the mesh reference pose without evaluating animation.
	FChiffonFrame Capture(const USkinnedMeshComponent& Component, const UChiffonDeformer& Deformer, const FVector& WorldWindVelocity = FVector::ZeroVector,
		TArray<FName>* ReferenceShapeBones = nullptr);

private:
	TArray<FGroup> Groups;
	uint64 BudgetFrame = MAX_uint64;
	TSharedPtr<FChiffonFrameUpdateBudget> UpdateBudget;
};
