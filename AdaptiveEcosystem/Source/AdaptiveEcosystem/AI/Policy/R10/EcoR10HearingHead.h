#pragma once

#include "AI/Policy/EcoSha256.h"
#include "Dom/JsonObject.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonSerializer.h"

struct FR10HearingInput
{
    float Channels[10]{};
    float Strength = 0;
};

struct FR10HearingHead
{
    // v1: 24 frozen parent logits followed by 10 auditory channels, then one bias per row.
    static constexpr int32 RowSize = 35;
    TArray<float> Weights;
    float Limit = 0;

    static FString Digest(const TArray<uint8>& Bytes)
    {
        char Hex[65];
        EcoSha256::HashHex(Bytes.GetData(), Bytes.Num(), Hex);
        return ANSI_TO_TCHAR(Hex);
    }

    bool Load(const FString& Path, const FString& Species, const TArray<uint8>& Parent)
    {
        FString Text;
        TSharedPtr<FJsonObject> Json;
        if (!FFileHelper::LoadFileToString(Text,*Path) ||
            !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text),Json) || !Json.IsValid()) return false;
        const auto Matches = [&](const TCHAR* Key,const FString& Expected)
        {
            FString Value;
            return Json->TryGetStringField(Key,Value) && Value==Expected;
        };
        FString Encoded;
        double Bound = 0.;
        TArray<uint8> Bytes;
        if (!Matches(TEXT("format"),TEXT("r10_footstep_linear_v1")) || !Matches(TEXT("species"),Species)
            || !Matches(TEXT("parent_file_sha256"),Digest(Parent)) || !Matches(TEXT("io_hash"),TEXT("aadfc469c517fc96"))
            || !Matches(TEXT("profile"),TEXT("r10_air_v1"))
            || !Matches(TEXT("cue_order"),TEXT("walk,run,sneak,forward,right,age,water,exposure,risk,evidence"))
            || !Json->TryGetNumberField(TEXT("delta_limit"),Bound) || !(Bound>0 && Bound<=16)
            || !Json->TryGetStringField(TEXT("weights_f32le_b64"),Encoded) || !FBase64::Decode(Encoded,Bytes)
            || Bytes.Num()!=24*RowSize*sizeof(float) || !Matches(TEXT("weights_sha256"),Digest(Bytes))) return false;
        TArray<float> Parsed;
        Parsed.SetNumUninitialized(24*RowSize);
        FMemory::Memcpy(Parsed.GetData(),Bytes.GetData(),Bytes.Num());
        for (float F : Parsed) if (!FMath::IsFinite(F)) return false;
        Weights=MoveTemp(Parsed);
        Limit=float(Bound);
        return true;
    }

    void Apply(float* Logits,const FR10HearingInput& Cue) const
    {
        if (Cue.Strength<=0 || Weights.IsEmpty()) return;
        float Output[24];
        for (int32 A=0; A<24; ++A)
        {
            const float* Row=Weights.GetData()+A*RowSize;
            float Sum=Row[34];
            for (int32 I=0; I<24; ++I) Sum+=Row[I]*Logits[I];
            for (int32 I=0; I<10; ++I) Sum+=Row[24+I]*Cue.Channels[I];
            if (!FMath::IsFinite(Sum)) return;
            Output[A]=Logits[A]+FMath::Clamp(Sum,-Limit,Limit);
            if (!FMath::IsFinite(Output[A])) return;
        }
        FMemory::Memcpy(Logits,Output,sizeof(Output));
    }
};
