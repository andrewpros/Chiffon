#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR
class UChiffonDeformer;

struct FChiffonInspectionShape
{
	FVector3f A, B;
	float Radius, Margin;
	FName Bone;
};

struct FChiffonInspectionOutput
{
	TArray<FVector3f> Positions;
	double GpuMs = -1;
};

// An isolated GPU history. Only the fixed reference pose is uploaded, never a live component pose.
class CHIFFON_API FChiffonInspectionSolver
{
public:
	bool Init(UChiffonDeformer& Asset, int32 LOD, const TArray<FVector3f>& Rest, FString& Error);
	// Bits: 1 Physics Asset, 2 skin/body, 4 self, 8 between groups, 16 backstop.
	void Submit(TArray<FVector> Velocities, int32 Mask, bool bGravity, bool bReset, bool bUnitWind,
		bool bSaveCalm, bool bRestoreCalm);
	bool Poll(TArray<FChiffonInspectionOutput>& Out, FString& Error);
	TArray<TArray<FChiffonInspectionShape>> Shapes;
	int32 EnabledMask = 0;
private:
	struct FHistory;
	TSharedPtr<FHistory> History;
};
#endif
