#pragma once

#include "CoreMinimal.h"

class UChiffonDeformer;
struct FChiffonCookedData;

bool BuildChiffonSkinReduction(const UChiffonDeformer& Deformer, FChiffonCookedData& Data, FString& Error);
