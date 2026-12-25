#include "AI/Policy/EcoFootstepHeadModel.h"

#include "AI/Policy/EcoV3Brain.h"
#include "EcoSha256.h"
#include "Dom/JsonObject.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonSerializer.h"

#include <type_traits>

namespace
{
    constexpr TCHAR ParentId[] = TEXT("v3_r7_g995_s1_20m@40d8710d");
    constexpr TCHAR ParentSha[] = TEXT("40d8710d5cb5ed80081b2c6651458cfb545e42418e4193ffbd31ca70c92999c9");

    FString Hash(const TArray<uint8>& Bytes)
    {
        char Hex[EcoSha256::kDigestBytes * 2 + 1];
        EcoSha256::HashHex(Bytes.GetData(), Bytes.Num(), Hex);
        return ANSI_TO_TCHAR(Hex);
    }

    bool TextIs(const FJsonObject& Object, const TCHAR* Key, const TCHAR* Expected)
    {
        FString Value;
        return Object.TryGetStringField(Key, Value) && Value == Expected;
    }

    bool NumberIs(const FJsonObject& Object, const TCHAR* Key, double Expected)
    {
        double Value = 0.;
        return Object.TryGetNumberField(Key, Value) && Value == Expected;
    }

    template<typename T, SIZE_T N>
    bool ArrayIs(const FJsonObject& Object, const TCHAR* Key, const T (&Expected)[N])
    {
        const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
        if (!Object.TryGetArrayField(Key, Values) || Values->Num() != N) return false;
        for (int32 Index = 0; Index < Values->Num(); ++Index)
        {
            if constexpr (std::is_arithmetic_v<T>)
            {
                double Value = 0.;
                if (!(*Values)[Index]->TryGetNumber(Value) || Value != Expected[Index]) return false;
            }
            else
            {
                FString Value;
                if (!(*Values)[Index]->TryGetString(Value) || Value != Expected[Index]) return false;
            }
        }
        return true;
    }
}

bool FEcoFootstepHeadModel::MatchesParent(const FEcoV3Brain& Brain)
{
    return Brain.Id == ParentId && Brain.ContractHash == EcoPolicyV3::kContractHashObs24Mask5
        && Brain.Net.ObsDim == 24 && Brain.WeightsSha256 == ParentSha;
}

bool FEcoFootstepHeadModel::Load(const FString& Path, FString& Reason)
{
    namespace Head = EcoFootstepHead;
    TArray<uint8> File;
    if (!FFileHelper::LoadFileToArray(File, *Path) || File.IsEmpty() || File.Num() > 64 * 1024)
    {
        Reason = TEXT("HeadFile");
        return false;
    }
    FString Json;
    FFileHelper::BufferToString(Json, File.GetData(), File.Num());
    TSharedPtr<FJsonObject> Root;
    if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid())
    {
        Reason = TEXT("HeadJson");
        return false;
    }
    constexpr const TCHAR* Inputs[] = {TEXT("walk_signal"), TEXT("run_signal"), TEXT("cue_age_norm"), TEXT("region_walk_risk")};
    constexpr const TCHAR* Actions[] = {TEXT("Continue"), TEXT("Alert"), TEXT("RetreatShort"), TEXT("RetreatLong")};
    constexpr int32 Dims[] = {Head::InputCount, Head::HiddenCount, Head::ActionCount};
    if (!TextIs(*Root, TEXT("format"), TEXT("eco_r7e_footstep_head")) || !NumberIs(*Root, TEXT("version"), 1)
        || !TextIs(*Root, TEXT("parent_id"), ParentId) || !TextIs(*Root, TEXT("parent_weights_sha256"), ParentSha)
        || !TextIs(*Root, TEXT("parent_contract"), TEXT("0xad7bad5e1acaf071"))
        || !ArrayIs(*Root, TEXT("inputs"), Inputs) || !ArrayIs(*Root, TEXT("actions"), Actions)
        || !ArrayIs(*Root, TEXT("dimensions"), Dims) || !ArrayIs(*Root, TEXT("target_cm"), Head::TargetCm)
        || !TextIs(*Root, TEXT("activation"), TEXT("tanh")) || !TextIs(*Root, TEXT("input_type"), TEXT("float32"))
        || !TextIs(*Root, TEXT("decision"), TEXT("first_direct_then_first_run"))
        || !NumberIs(*Root, TEXT("cue_ttl_seconds"), Head::CueLifetimeSeconds)
        || !NumberIs(*Root, TEXT("input_min"), 0.) || !NumberIs(*Root, TEXT("input_max"), 1.))
    {
        Reason = TEXT("HeadContract");
        return false;
    }
    FString Encoded;
    TArray<uint8> Bytes;
    constexpr int32 Count = Head::InputCount * Head::HiddenCount + Head::HiddenCount
        + Head::HiddenCount * Head::ActionCount + Head::ActionCount;
    if (!Root->TryGetStringField(TEXT("weights_f32le_b64"), Encoded) || !FBase64::Decode(Encoded, Bytes)
        || Bytes.Num() != Count * sizeof(float))
    {
        Reason = TEXT("HeadWeights");
        return false;
    }
    const FString Digest = Hash(Bytes);
    const FString ModelId = FString(TEXT("r7e_footstep@")) + Digest.Left(8);
    if (!TextIs(*Root, TEXT("weights_sha256"), *Digest) || !TextIs(*Root, TEXT("id"), *ModelId))
    {
        Reason = TEXT("HeadDigest");
        return false;
    }
    FEcoFootstepHeadModel Parsed;
    int32 Offset = 0;
    const auto Decode = [&Bytes, &Offset](auto& Layer)
    {
        for (float& Value : Layer)
        {
            const uint8* Raw = Bytes.GetData() + Offset;
            const uint32 Bits = uint32(Raw[0]) | (uint32(Raw[1]) << 8) | (uint32(Raw[2]) << 16) | (uint32(Raw[3]) << 24);
            FMemory::Memcpy(&Value, &Bits, sizeof(Value));
            if (!FMath::IsFinite(Value)) return false;
            Offset += sizeof(Value);
        }
        return true;
    };
    if (!Decode(Parsed.Actor.W0) || !Decode(Parsed.Actor.B0) || !Decode(Parsed.Actor.W1) || !Decode(Parsed.Actor.B1))
    {
        Reason = TEXT("HeadNonFinite");
        return false;
    }
    Parsed.Id = ModelId;
    Parsed.WeightsSha = Digest;
    Parsed.FileSha = Hash(File);
    *this = MoveTemp(Parsed);
    Reason.Reset();
    return true;
}
