#pragma once

#include "CoreMinimal.h"
#include "ChiffonInspectionSession.generated.h"

class UChiffonDeformer;

/** Transient fixed-step inspection driver. Output is consumed in submission order by chiffon.inspection. */
UCLASS(Transient)
class UChiffonInspectionSession : public UObject
{
	GENERATED_BODY()
public:
	UFUNCTION(BlueprintCallable, Category="Chiffon|Inspection")
	bool PrepareInspection(UChiffonDeformer* Deformer, int32 LOD, const TArray<FName>& BodySlots);

	/** Submit one fixed 60 Hz case. A saved zero-wind case can seed any number of independent wind cases. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Inspection")
	bool SubmitFrames(const TArray<FVector>& Winds, int32 Mask, bool bGravity, bool bReset, bool bUnitWind,
		bool bSaveCalm = false, bool bRestoreCalm = false);

	/** Empty while busy. Returns up to eight frames, one numeric row per card in frame-major order. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Inspection")
	FString CollectFrames();

	/** Do not submit more work. Poll until both the readback and CPU task have drained. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Inspection")
	bool DrainInspection();

	/** Compare subsequent frames with the last collected frame. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Inspection")
	void MarkBaseline();

	/** Current output batch only. Local frame -1 selects undeformed mesh. */
	UFUNCTION(BlueprintCallable, Category="Chiffon|Inspection")
	FString CapturePoints(int32 LocalFrame, int32 Group);

	UPROPERTY(BlueprintReadOnly, Category="Chiffon|Inspection") FString Failure;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon|Inspection") FString ReferenceRows;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon|Inspection") FString CalmRows;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon|Inspection") int32 EnabledMask = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon|Inspection") int32 BodyFaces = 0;
	UPROPERTY(BlueprintReadOnly, Category="Chiffon|Inspection") TArray<FName> ShapeBones;
private:
	TSharedPtr<struct FChiffonInspectionData> Inspection;
};
