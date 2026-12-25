#pragma once

#include "AI/Policy/EcoFootstepHeadModel.h"
#include "AI/Social/Senses/EcoNoiseSubsystem.h"
#include "Subsystems/WorldSubsystem.h"
#include "EcoDeerFootstepHabituation.generated.h"

class UCanvas;

namespace EcoDeerFootsteps
{
    inline constexpr double QuietSeconds = 3.;
    inline constexpr double GraceDays = 3.;
    inline constexpr double HalfLifeDays = 3.;
    inline constexpr double DefaultRisk = .72;
    inline constexpr double DefaultLearningRate = .32;

    struct FRisk
    {
        double Anchor = DefaultRisk;
        double AnchorDay = -1.;
        double LastHeardDay = -1.;

        double Retention(double Day) const;
        double Read(double Day, double Initial) const;
        void Hear(double Day, double Initial);
        double Learn(double Day, double Initial, double Rate, bool bDamage);
    };

    double RetreatCm(EcoNoise::EGait Gait, double Risk);

    using EPhase = EcoFootstepHead::EPhase;
    struct FIntent
    {
        EPhase Phase = EPhase::None;
        FVector Direction = FVector::ZeroVector;
        double RemainingCm = 0.;
        EcoNoise::EGait Gait = EcoNoise::EGait::Unknown;
        bool bFixedRunPace = false;
    };
}

/** Transient, authority-only regional learning and directly observed deer reactions. */
UCLASS()
class ADAPTIVEECOSYSTEM_API UEcoDeerFootstepHabituation : public UWorldSubsystem
{
    GENERATED_BODY()
public:
    bool ShouldCreateSubsystem(UObject* Outer) const override;
    void Deinitialize() override;
    bool BeginBoundary(double ServerSeconds);
    void ConfigurePolicy(const FString& Filename, const FEcoV3Brain& Brain);
    bool UsesLearnedPolicy() const { return PolicyMode == 2; }
    void EndBoundary();
    void ResetSession();
    void Dump() const;
    void Hear(FName Region, int64 Deer, TWeakObjectPtr<APlayerController> Source, uint64 Event,
        EcoNoise::EGait Gait, float Signal, const FVector& Sound, const FVector& Position, bool bSeen, double CueAge = 0.);
    void Damage(FName Region, int64 Deer, APlayerController* Source, double ServerSeconds, double AppliedHp = 0.);
    EcoDeerFootsteps::FIntent Control(FName Region, int64 Deer, const FVector& Position, const FVector& Heading, FName BlockReason,
        const EcoPolicyV3::FPolicyNetV3* Parent = nullptr, const float* ParentObs = nullptr, int32 ParentAction = -1);
    void Moved(FName Region, int64 Deer, const FVector& Position, double Food = 0., double Move = 0.);
    EcoDeerFootsteps::EPhase Applied(FName Region, int64 Deer) const;

private:
    friend class FEcoDeerFootstepEncounterTest;

    struct FEncounter
    {
        uint64 Id = 0;
        double FirstWalk = -1.;
        double LastHeard = -1.;
        bool bRun = false;
        bool bDamage = false;
        bool bAmbiguousDamage = false;
        TMap<int64, double> Listeners;
    };

    struct FRegion
    {
        EcoDeerFootsteps::FRisk Risk;
        TMap<TWeakObjectPtr<APlayerController>, FEncounter> Encounters;
        TMap<uint64, double> AnchoredEvents;
        int32 Safe = 0;
        int32 Harm = 0;
        int32 Excluded = 0;
    };

    struct FCue
    {
        uint64 Encounter = 0;
        uint64 Event = 0;
        TWeakObjectPtr<APlayerController> Source;
        FVector Sound = FVector::ZeroVector;
        double Age = 0.;
        float Strength[2]{};
        bool bSeen = false;
        bool bOffersDecision = false;
    };

    struct FDeer
    {
        FName Region;
        FVector Position = FVector::ZeroVector;
        FVector Sound = FVector::ZeroVector;
        FVector Start = FVector::ZeroVector;
        FVector Away = FVector::ZeroVector;
        double TargetCm = 0.;
        double ActualCm = 0.;
        double Started = -1.;
        double ScanStarted = -1.;
        double LastVisit = -1.;
        double LastCue = -1.;
        float Signal = 0.f;
        uint64 Encounter = 0;
        uint64 Decision = 0;
        int32 Action = -1;
        double Food = 0.;
        double Move = 0.;
        double Damage = 0.;
        EcoNoise::EGait Gait = EcoNoise::EGait::Unknown;
        EcoDeerFootsteps::EPhase Phase = EcoDeerFootsteps::EPhase::None;
        bool bInReaction = false;
        FName Reason;
        TMap<uint64, double> HeardEvents;
        TMap<uint64, double> ReactedEncounters;
        TMap<uint64, uint8> HeardGaits;
        TArray<FCue, TInlineAllocator<2>> Cues;
    };

    struct FDamage
    {
        FName Region;
        int64 Deer = 0;
        TWeakObjectPtr<APlayerController> Source;
        double At = -1.;
    };

    void Close(FName Region, FRegion& State, TWeakObjectPtr<APlayerController> Source);
    void ApplyDamage(const FDamage& Hit, FEncounter& Encounter);
    void SelectPolicy(FName Region, int64 Deer, FDeer& Listener, const FVector& Position, FName BlockReason,
        const EcoPolicyV3::FPolicyNetV3* Parent, const float* ParentObs, int32 ParentAction);
    void LogResult(FName Region, int64 Deer, FDeer& Listener, const TCHAR* Reason);
    void Draw(UCanvas* Canvas, APlayerController* Player);
    FString Describe(FName Region, double CurrentDay) const;

    TMap<FName, FRegion> Regions;
    TMap<int64, FDeer> DeerStates;
    TArray<FDamage> PendingDamage;
    FDelegateHandle DrawHandle;
    uint64 NextEncounter = 1;
    uint64 NextDecision = 1;
    int32 Epoch = 0;
    double Now = -1.;
    double Day = -1.;
    double Initial = EcoDeerFootsteps::DefaultRisk;
    double Rate = EcoDeerFootsteps::DefaultLearningRate;
    bool bClockValid = false;
    bool bConfigured = false;
    int32 PolicyMode = 1;
    FEcoFootstepHeadModel Head;
    FString PolicyStatus;
    FString ParentId;
    FString ParentSha;
};
