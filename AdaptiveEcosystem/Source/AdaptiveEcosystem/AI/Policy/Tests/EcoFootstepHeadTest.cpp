#if WITH_DEV_AUTOMATION_TESTS

#include "AI/Policy/EcoFootstepHeadModel.h"
#include "AI/Policy/EcoV3Brain.h"
#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEcoFootstepHeadGoldenTest, "AdaptiveEcosystem.DeerFootsteps.HeadGolden",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEcoFootstepHeadGoldenTest::RunTest(const FString& Parameters)
{
    namespace Head = EcoFootstepHead;
    const auto Parent = FEcoV3BrainRegistry::Default();
    if (!TestTrue(TEXT("R7e verified parent"), FEcoFootstepHeadModel::MatchesParent(*Parent))) return false;
    TestFalse(TEXT("R1b rejected as parent"), FEcoFootstepHeadModel::MatchesParent(*FEcoV3BrainRegistry::Builtin()));

    FEcoFootstepHeadModel Model;
    FString Reason;
    const FString ModelPath = FPaths::ProjectDir() / TEXT("EcoBrains/r7e_footstep_head.json");
    if (!TestTrue(TEXT("Read and verify the deployed model"), Model.Load(ModelPath, Reason)))
    {
        AddError(Reason);
        return false;
    }
    FString Json;
    const FString GoldenFile = FPaths::ProjectDir() / TEXT("Tools/R7eFootsteps/results/golden.json");
    if (!TestTrue(TEXT("Read Golden vectors"), FFileHelper::LoadFileToString(Json, *GoldenFile))) return false;
    TSharedPtr<FJsonObject> Root;
    if (!TestTrue(TEXT("Parse Golden vectors"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root))) return false;
    const TArray<TSharedPtr<FJsonValue>>* Vectors = nullptr;
    if (!TestTrue(TEXT("Contains all parent Golden cases"), Root->TryGetArrayField(TEXT("vectors"), Vectors) && Vectors->Num() == 26))
        return false;
    float Maximum = 0.f;
    for (const auto& Value : *Vectors)
    {
        const TSharedPtr<FJsonObject> Row = Value->AsObject();
        float Obs[24], Hearing[Head::ObservationCount], Hidden[EcoPolicyV3::kHiddenDim], Logits[Head::ActionCount];
        const auto& ParentObs = Row->GetArrayField(TEXT("parent"));
        const auto& HearingObs = Row->GetArrayField(TEXT("hearing"));
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(Obs); ++Index) Obs[Index] = float(ParentObs[Index]->AsNumber());
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(Hearing); ++Index) Hearing[Index] = float(HearingObs[Index]->AsNumber());
        EcoPolicyV3::ComputeHidden(Parent->Net, Obs, Hidden);
        const int32 Chosen = Model.Actor.Decide(Hidden, Hearing, Logits);
        const auto& ExpectedHidden = Row->GetArrayField(TEXT("hidden"));
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(Hidden); ++Index)
            TestTrue(TEXT("Frozen hidden feature tolerance"), FMath::Abs(Hidden[Index] - ExpectedHidden[Index]->AsNumber()) <= 1e-4);
        const auto& ExpectedLogits = Row->GetArrayField(TEXT("logits"));
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(Logits); ++Index)
            Maximum = FMath::Max(Maximum, FMath::Abs(Logits[Index] - float(ExpectedLogits[Index]->AsNumber())));
        TestEqual(TEXT("Same deploy action"), Chosen, Row->GetIntegerField(TEXT("action")));
    }
    TestTrue(TEXT("Maximum logit error <= 1e-4"), Maximum <= 1e-4f);
    AddInfo(FString::Printf(TEXT("Head=%s Sha256=%s MaxLogitError=%.9g"), *Model.Id, *Model.WeightsSha, Maximum));
    Head::FActor Tie;
    float Hidden[EcoPolicyV3::kHiddenDim]{}, Hearing[Head::ObservationCount]{}, Logits[Head::ActionCount];
    TestEqual(TEXT("Exact tie selects lowest index"), Tie.Decide(Hidden, Hearing, Logits), 0);
    Tie.B1[3] = 1e-7f;
    TestEqual(TEXT("Near tie selects true maximum"), Tie.Decide(Hidden, Hearing, Logits), 3);
    return true;
}

#endif
