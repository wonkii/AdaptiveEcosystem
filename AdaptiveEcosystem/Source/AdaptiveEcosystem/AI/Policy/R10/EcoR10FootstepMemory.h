#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectKey.h"

// A slot owns this object only while its UID matches. All times are R10 simulation seconds.
struct FR10FootstepMemory
{
    enum class EOutcome : uint8 { Unknown, Safe, Harm };
    struct FCue
    {
        double Exposure = 0;
        // OutcomeEvidence and HarmEvidence are sufficient statistics for a
        // Bernoulli risk estimate with a symmetric unit-strength prior.
        double OutcomeEvidence = 0;
        double HarmEvidence = 0;
        double Updated = 0;
        int32 Encounters = 0;
        double Decay(double Now) const
        {
            return FMath::Exp2(-FMath::Max(0., Now - Updated) / 86400.);
        }
        double Read(double Now) const { return Exposure * Decay(Now); }
        double Risk(double Now) const
        {
            const double D = Decay(Now);
            return (.5 + HarmEvidence * D) / (1. + OutcomeEvidence * D);
        }
    };
    struct FEncounter
    {
        FName Anchor;
        uint8 Gait = 0;
        double Last = 0;
        int64 FirstEvent = 0;
        EOutcome Outcome = EOutcome::Unknown;
    };
    int64 Owner = 0;
    TMap<FName, TMap<uint8, FCue>> Regions;
    TMap<FObjectKey, FEncounter> Open;

    void Advance(int64 Uid, double Now)
    {
        if (Owner != Uid)
        {
            Regions.Reset();
            Open.Reset();
            Owner = Uid;
        }
        for (auto It = Open.CreateIterator(); It; ++It)
        {
            const auto& E = It.Value();
            if (Now - E.Last < 3.) continue;
            if (!E.Anchor.IsNone() && E.Gait)
            {
                FCue& Cue = Regions.FindOrAdd(E.Anchor).FindOrAdd(E.Gait);
                const double D = Cue.Decay(Now);
                Cue.Exposure = Cue.Exposure * D + 1.;
                Cue.OutcomeEvidence = Cue.OutcomeEvidence * D + (E.Outcome != EOutcome::Unknown);
                Cue.HarmEvidence = Cue.HarmEvidence * D + (E.Outcome == EOutcome::Harm);
                Cue.Updated = Now;
                ++Cue.Encounters;
            }
            It.RemoveCurrent();
        }
    }

    // The caller must confirm actual player damage or full coverage of a safe encounter.
    // A repeated receipt only sets the same outcome. Closing is the sole memory writer.
    bool Confirm(int64 Uid, FObjectKey Player, int64 FirstEvent, EOutcome Outcome)
    {
        FEncounter* E = Open.Find(Player);
        if (Owner != Uid || !E || E->FirstEvent != FirstEvent || Outcome == EOutcome::Unknown) return false;
        if (E->Outcome != EOutcome::Harm) E->Outcome = Outcome;
        return true;
    }

    double Hear(FObjectKey Player, FName Current, uint8 Gait, double Now, int64 EventId)
    {
        auto* E = Open.Find(Player);
        if (!E) Open.Add(Player, {Current, Gait, Now, EventId});
        else
        {
            E->Last = Now;
            if (E->Gait != Gait) E->Gait = 0;
        }
        const auto* Region = Regions.Find(Current);
        const auto* Cue = Region ? Region->Find(Gait) : nullptr;
        return Cue ? Cue->Read(Now) : 0.;
    }
};
