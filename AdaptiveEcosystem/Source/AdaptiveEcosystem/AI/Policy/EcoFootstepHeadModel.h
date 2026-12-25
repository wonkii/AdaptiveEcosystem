#pragma once

#include "CoreMinimal.h"
#include "AI/Policy/EcoFootstepHeadInference.h"

struct FEcoV3Brain;

struct FEcoFootstepHeadModel
{
    EcoFootstepHead::FActor Actor;
    FString Id;
    FString WeightsSha;
    FString FileSha;

    bool Load(const FString& Path, FString& Reason);
    static bool MatchesParent(const FEcoV3Brain& Brain);
};
