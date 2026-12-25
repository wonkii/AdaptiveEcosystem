#pragma once

#include "EcoPolicyV3Inference.h"

namespace EcoFootstepHead
{
    inline constexpr int ObservationCount = 4;
    inline constexpr int InputCount = EcoPolicyV3::kHiddenDim + ObservationCount;
    inline constexpr int HiddenCount = 32;
    inline constexpr int ActionCount = 4;
    inline constexpr double OrientSeconds = .32;
    inline constexpr double RetreatDeadline = 2.6;
    inline constexpr double ScanSeconds = 1.2;
    inline constexpr double MaxScanSeconds = 2.4;
    inline constexpr double ArrivalCm = 8.;
    inline constexpr double CueLifetimeSeconds = .6;
    inline constexpr double TargetCm[ActionCount] = {0., 0., 200., 410.};

    enum class EPhase : unsigned char { None, Orient, Retreat, Scan };

    inline EPhase ReactionPhase(double Now, double Started, double LastCue, double RemainingCm, double& ScanStarted)
    {
        const double Age = Now - Started;
        if (Age < OrientSeconds) return EPhase::Orient;
        if (ScanStarted < 0. && RemainingCm > ArrivalCm && Age < RetreatDeadline) return EPhase::Retreat;
        if (ScanStarted < 0.) ScanStarted = Now;
        const double Scan = Now - ScanStarted;
        if (Scan >= ScanSeconds && (Now - LastCue >= CueLifetimeSeconds || Scan >= MaxScanSeconds))
            return EPhase::None;
        return EPhase::Scan;
    }

    struct FActor
    {
        float W0[HiddenCount * InputCount]{};
        float B0[HiddenCount]{};
        float W1[ActionCount * HiddenCount]{};
        float B1[ActionCount]{};

        int Decide(const float* Hidden, const float* Hearing, float* Logits) const
        {
            float Layer[HiddenCount];
            for (int Row = 0; Row < HiddenCount; ++Row)
            {
                float Sum = B0[Row];
                const float* Weight = W0 + Row * InputCount;
                for (int Column = 0; Column < EcoPolicyV3::kHiddenDim; ++Column)
                    Sum += Weight[Column] * Hidden[Column];
                for (int Column = 0; Column < ObservationCount; ++Column)
                    Sum += Weight[EcoPolicyV3::kHiddenDim + Column] * Hearing[Column];
                Layer[Row] = std::tanh(Sum);
            }
            int Best = 0;
            for (int Row = 0; Row < ActionCount; ++Row)
            {
                float Sum = B1[Row];
                for (int Column = 0; Column < HiddenCount; ++Column)
                    Sum += W1[Row * HiddenCount + Column] * Layer[Column];
                Logits[Row] = Sum;
                if (Logits[Row] > Logits[Best]) Best = Row;
            }
            return Best;
        }
    };
}
