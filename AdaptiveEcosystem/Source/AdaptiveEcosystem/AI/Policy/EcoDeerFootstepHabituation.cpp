#include "AI/Policy/EcoDeerFootstepHabituation.h"
#include "AI/Policy/EcoV3Brain.h"
#include "Debug/DebugDrawService.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"
#include "World/EcologyRegion.h"
#include "World/EcoWorldClockSubsystem.h"

namespace
{
    TAutoConsoleVariable<float> InitialRisk(TEXT("eco.DeerFootsteps.InitialRisk"), .72f, TEXT("Initial walk risk, sampled when a session starts."));
    TAutoConsoleVariable<float> LearningRate(TEXT("eco.DeerFootsteps.LearningRate"), .32f, TEXT("Walk outcome learning rate, sampled when a session starts."));
    TAutoConsoleVariable<int32> ShowHud(TEXT("eco.DeerFootsteps.HUD"), 1, TEXT("Show the authority footstep experiment HUD."));
    TAutoConsoleVariable<int32> LogDetails(TEXT("eco.DeerFootsteps.Log"), 0, TEXT("Log each direct footstep reception and each applied reaction."));
    TAutoConsoleVariable<int32> ExperimentMode(TEXT("eco.DeerFootsteps.PolicyMode"), -1,
        TEXT("On the R7e head map, sample at Play start: -1 map default, 0 R7e, 1 rules, 2 learned."));
    TAutoConsoleVariable<FString> SelectedDeer(TEXT("eco.DeerFootsteps.Deer"), TEXT("0"), TEXT("Select a stable deer ID for the HUD. 0 follows the nearest deer."));
    FAutoConsoleCommandWithWorld DumpRegions(TEXT("eco.DeerFootsteps.Dump"), TEXT("Read the authority clock and all regional footstep learning values."),
        FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
        {
            if (const auto* Habituation = World ? World->GetSubsystem<UEcoDeerFootstepHabituation>() : nullptr)
                Habituation->Dump();
        }));

    const TCHAR* GaitName(EcoNoise::EGait Gait)
    {
        switch (Gait)
        {
        case EcoNoise::EGait::Walk: return TEXT("Walk");
        case EcoNoise::EGait::Run: return TEXT("Run");
        case EcoNoise::EGait::Sneak: return TEXT("Sneak");
        default: return TEXT("None");
        }
    }

    const TCHAR* ActionName(int32 Action)
    {
        static const TCHAR* Names[] = {TEXT("Continue"), TEXT("Alert"), TEXT("RetreatShort"), TEXT("RetreatLong")};
        return Action >= 0 && Action < UE_ARRAY_COUNT(Names) ? Names[Action] : TEXT("None");
    }
}

double EcoDeerFootsteps::FRisk::Retention(double Day) const
{
    return LastHeardDay < 0. ? 1. : FMath::Pow(2., -FMath::Max(0., Day - LastHeardDay - GraceDays) / HalfLifeDays);
}

double EcoDeerFootsteps::FRisk::Read(double Day, double Initial) const
{
    if (LastHeardDay < 0.) return Initial;
    const double GraceEnd = LastHeardDay + GraceDays;
    const double Decay = FMath::Max(0., Day - FMath::Max(AnchorDay, GraceEnd));
    return Initial + (Anchor - Initial) * FMath::Pow(2., -Decay / HalfLifeDays);
}

void EcoDeerFootsteps::FRisk::Hear(double Day, double Initial)
{
    Anchor = Read(Day, Initial);
    AnchorDay = LastHeardDay = Day;
}

double EcoDeerFootsteps::FRisk::Learn(double Day, double Initial, double Rate, bool bDamage)
{
    const double Before = Read(Day, Initial);
    Anchor = FMath::Clamp(Before + Rate * ((bDamage ? 1. : 0.) - Before), 0., 1.);
    AnchorDay = Day;
    return Anchor;
}

double EcoDeerFootsteps::RetreatCm(EcoNoise::EGait Gait, double Risk)
{
    if (Gait == EcoNoise::EGait::Run) return 530.;
    return 410. * FMath::Clamp((Risk - .13) / (.72 - .13), 0., 1.);
}

bool UEcoDeerFootstepHabituation::ShouldCreateSubsystem(UObject* Outer) const
{
    const UWorld* World = Cast<UWorld>(Outer);
    return Super::ShouldCreateSubsystem(Outer) && World && World->IsGameWorld() && World->GetNetMode() != NM_Client;
}

void UEcoDeerFootstepHabituation::ResetSession()
{
    Regions.Reset();
    DeerStates.Reset();
    PendingDamage.Reset();
    NextEncounter = 1;
    NextDecision = 1;
    Epoch = 0;
    Now = Day = -1.;
    bClockValid = false;
}

void UEcoDeerFootstepHabituation::Deinitialize()
{
    if (DrawHandle.IsValid()) UDebugDrawService::Unregister(DrawHandle);
    ResetSession();
    Super::Deinitialize();
}

bool UEcoDeerFootstepHabituation::BeginBoundary(double ServerSeconds)
{
    const auto* Clock = GetWorld()->GetSubsystem<UEcoWorldClockSubsystem>();
    int32 SampleEpoch = 0;
    double SampleDay = 0.;
    if (!Clock || !Clock->GetEcologyDaysAt(ServerSeconds, SampleEpoch, SampleDay))
    {
        if (bClockValid || Now < 0.)
            UE_LOG(LogTemp, Warning, TEXT("[DeerFootsteps] Authority ecology clock unavailable. Sampling paused."));
        bClockValid = false;
        Now = FMath::Max(0., Now);
        return false;
    }
    if (Epoch != SampleEpoch || ServerSeconds < Now || SampleDay < Day)
    {
        ResetSession();
        Epoch = SampleEpoch;
        Initial = FMath::Clamp(double(InitialRisk.GetValueOnGameThread()), 0., 1.);
        Rate = FMath::Clamp(double(LearningRate.GetValueOnGameThread()), 0., 1.);
    }
    bClockValid = true;
    Now = ServerSeconds;
    Day = SampleDay;
    if (!DrawHandle.IsValid() && GetWorld()->GetNetMode() != NM_DedicatedServer)
        DrawHandle = UDebugDrawService::Register(TEXT("Game"), FDebugDrawDelegate::CreateUObject(this, &UEcoDeerFootstepHabituation::Draw));
    return true;
}

void UEcoDeerFootstepHabituation::ConfigurePolicy(const FString& Filename, const FEcoV3Brain& Brain)
{
    if (Filename.IsEmpty()) return;
    if (bConfigured && PolicyMode != 2) return;
    ParentId = Brain.Id;
    ParentSha = Brain.WeightsSha256;
    FString Reason;
    if (bConfigured)
    {
        if (FEcoFootstepHeadModel::MatchesParent(Brain)) return;
        Reason = TEXT("ParentChanged");
        PolicyMode = 0;
        DeerStates.Reset();
    }
    else
    {
        bConfigured = true;
        const int32 Mode = ExperimentMode.GetValueOnGameThread();
        PolicyMode = Mode == -1 ? 2 : FMath::Clamp(Mode, 0, 2);
        if (PolicyMode == 2)
        {
            if (!FEcoFootstepHeadModel::MatchesParent(Brain)) Reason = TEXT("ParentMismatch");
            else if (FPaths::GetCleanFilename(Filename) != Filename || FPaths::GetExtension(Filename) != TEXT("json"))
                Reason = TEXT("HeadName");
            else Head.Load(FPaths::ProjectDir() / TEXT("EcoBrains") / Filename, Reason);
            if (!Reason.IsEmpty()) PolicyMode = 0;
        }
    }
    PolicyStatus = PolicyMode == 2 ? Head.Id : PolicyMode == 1 ? TEXT("Fixed rules") : TEXT("R7e only");
    if (!Reason.IsEmpty()) PolicyStatus += FString::Printf(TEXT(" (%s)"), *Reason);
    UE_LOG(LogTemp, Log, TEXT("[R7eFootstepHead] Epoch=%d Mode=%d Status=%s Parent=%s ParentSha=%s HeadSha=%s FileSha=%s"),
        Epoch, PolicyMode, *PolicyStatus, *ParentId, *ParentSha, *Head.WeightsSha, *Head.FileSha);
}

void UEcoDeerFootstepHabituation::Hear(FName Region, int64 Deer, TWeakObjectPtr<APlayerController> Source,
    uint64 Event, EcoNoise::EGait Gait, float Signal, const FVector& Sound, const FVector& Position, bool bSeen, double CueAge)
{
    using namespace EcoDeerFootsteps;
    if (PolicyMode == 0 || !bClockValid || Region.IsNone() || Deer <= 0 || !Source.IsValid() || Event == 0
        || (Gait != EcoNoise::EGait::Walk && Gait != EcoNoise::EGait::Run)) return;
    FDeer& Listener = DeerStates.FindOrAdd(Deer);
    if (Listener.Region != Region)
    {
        Listener = {};
        Listener.Region = Region;
    }
    if (Listener.HeardEvents.Contains(Event)) return;
    Listener.HeardEvents.Add(Event, Now);

    FRegion& State = Regions.FindOrAdd(Region);
    const bool bNewEvent = !State.AnchoredEvents.Contains(Event);
    if (FEncounter* Existing = State.Encounters.Find(Source);
        Existing && Now - Existing->LastHeard >= QuietSeconds && bNewEvent)
    {
        for (const FDamage& Hit : PendingDamage)
            if (Hit.Region == Region && Hit.Source == Source) ApplyDamage(Hit, *Existing);
        Close(Region, State, Source);
    }
    if (!bNewEvent && !State.Encounters.Contains(Source)) return;
    FEncounter& Encounter = State.Encounters.FindOrAdd(Source);
    if (Encounter.Id == 0) Encounter.Id = NextEncounter++;
    if (!Encounter.Listeners.Contains(Deer)) Encounter.Listeners.Add(Deer, Now);
    if (bNewEvent)
    {
        State.AnchoredEvents.Add(Event, Now);
        State.Risk.Hear(Day, Initial);
        Encounter.LastHeard = Now;
        Encounter.bRun |= Gait == EcoNoise::EGait::Run;
        if (Gait == EcoNoise::EGait::Walk && Encounter.FirstWalk < 0.) Encounter.FirstWalk = Now;
    }

    if (UsesLearnedPolicy())
    {
        FCue* Cue = Listener.Cues.FindByPredicate([&Encounter](const FCue& Item) { return Item.Encounter == Encounter.Id; });
        if (!Cue)
        {
            Cue = &Listener.Cues.AddDefaulted_GetRef();
            Cue->Encounter = Encounter.Id;
            Cue->Source = Source;
        }
        const bool bRun = Gait == EcoNoise::EGait::Run;
        const uint8 Bit = bRun ? 2 : 1;
        uint8& Gaits = Listener.HeardGaits.FindOrAdd(Encounter.Id);
        Cue->bOffersDecision |= Gaits == 0 || (bRun && !(Gaits & Bit));
        Gaits |= Bit;
        Listener.ReactedEncounters.Add(Encounter.Id, Now);
        Cue->Strength[bRun] = FMath::Max(Cue->Strength[bRun], FMath::Clamp(Signal, 0.f, 1.f));
        if (Cue->Event == 0 || CueAge < Cue->Age || (CueAge == Cue->Age && Event > Cue->Event))
        {
            Cue->Event = Event;
            Cue->Age = CueAge;
            Cue->Sound = Sound;
            Cue->bSeen = bSeen;
        }
        if (Listener.Encounter == Encounter.Id)
        {
            Listener.LastCue = Now;
            Listener.Sound = Cue->Sound;
        }
        if (LogDetails.GetValueOnGameThread())
            UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] Heard Region=%s Deer=%lld Source=%s Event=%llu Gait=%s Signal=%.3f At=%.3f Day=%.5f Encounter=%llu Seen=%d Risk=%.4f"),
                *Region.ToString(), Deer, *GetNameSafe(Source.Get()), Event, GaitName(Gait), Signal, Now, Day,
                Encounter.Id, bSeen, State.Risk.Read(Day, Initial));
        return;
    }

    const bool bEscalate = Listener.Encounter == Encounter.Id && Gait == EcoNoise::EGait::Run
        && Listener.Gait != EcoNoise::EGait::Run;
    const bool bStart = !Listener.ReactedEncounters.Contains(Encounter.Id)
        && (!Listener.bInReaction || Listener.Gait != EcoNoise::EGait::Run || Gait == EcoNoise::EGait::Run);
    if (bStart || bEscalate)
    {
        Listener.LastCue = Now;
        Listener.Signal = Signal;
        Listener.ReactedEncounters.Add(Encounter.Id, Now);
        Listener.Encounter = Encounter.Id;
        Listener.Gait = Gait;
        Listener.Sound = Sound;
        Listener.Start = Position;
        Listener.Away = (Position - Sound).GetSafeNormal2D();
        Listener.TargetCm = RetreatCm(Gait, State.Risk.Read(Day, Initial));
        Listener.ActualCm = 0.;
        Listener.Started = Now;
        Listener.ScanStarted = -1.;
        Listener.bInReaction = true;
    }
    else if (Listener.Encounter == Encounter.Id && Gait == Listener.Gait)
    {
        Listener.LastCue = Now;
        Listener.Signal = Signal;
        Listener.Sound = Sound;
    }
    if (LogDetails.GetValueOnGameThread())
        UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] Heard Region=%s Deer=%lld Source=%s Event=%llu Gait=%s Signal=%.3f At=%.3f Day=%.5f Encounter=%llu Seen=%d Risk=%.4f TargetCm=%.0f"),
            *Region.ToString(), Deer, *GetNameSafe(Source.Get()), Event, GaitName(Gait), Signal, Now, Day,
            Encounter.Id, bSeen, State.Risk.Read(Day, Initial), Listener.TargetCm);
}

void UEcoDeerFootstepHabituation::Damage(FName Region, int64 Deer, APlayerController* Source, double ServerSeconds, double AppliedHp)
{
    if (PolicyMode == 0 || Epoch <= 0 || !IsValid(Source) || Region.IsNone() || Deer <= 0 || !FMath::IsFinite(ServerSeconds)) return;
    PendingDamage.Add({Region, Deer, Source, ServerSeconds});
    if (FDeer* Listener = DeerStates.Find(Deer); Listener && Listener->Region == Region && Listener->Decision != 0)
    {
        const FRegion* State = Regions.Find(Region);
        const FEncounter* Encounter = State ? State->Encounters.Find(Source) : nullptr;
        if (Encounter && Encounter->Id == Listener->Encounter && ServerSeconds > Listener->Started)
            Listener->Damage += AppliedHp;
    }
}

void UEcoDeerFootstepHabituation::ApplyDamage(const FDamage& Hit, FEncounter& Encounter)
{
    const double* Joined = Encounter.Listeners.Find(Hit.Deer);
    if (!Joined || Encounter.FirstWalk < 0. || Hit.At >= Encounter.LastHeard + EcoDeerFootsteps::QuietSeconds) return;
    const bool bOrdered = Hit.At > FMath::Max(*Joined, Encounter.FirstWalk);
    Encounter.bDamage |= bOrdered;
    Encounter.bAmbiguousDamage |= !bOrdered;
}

void UEcoDeerFootstepHabituation::Close(FName Region, FRegion& State, TWeakObjectPtr<APlayerController> Source)
{
    using namespace EcoDeerFootsteps;
    FEncounter Encounter;
    if (!State.Encounters.RemoveAndCopyValue(Source, Encounter)) return;
    const TCHAR* Result = TEXT("Safe");
    if (!Source.IsValid() || !Source->GetPawn()) Result = TEXT("Disconnected");
    else if (Encounter.bRun) Result = TEXT("RunOrMixed");
    else if (Encounter.FirstWalk < 0. || Encounter.bAmbiguousDamage) Result = TEXT("Unordered");
    else Result = Encounter.bDamage ? TEXT("Damage") : TEXT("Safe");

    const bool bLearn = Source.IsValid() && Source->GetPawn() && !Encounter.bRun
        && Encounter.FirstWalk >= 0. && !Encounter.bAmbiguousDamage;
    const double Before = State.Risk.Read(Day, Initial);
    const double After = bLearn ? State.Risk.Learn(Day, Initial, Rate, Encounter.bDamage) : Before;
    if (!bLearn) ++State.Excluded;
    else if (Encounter.bDamage) ++State.Harm;
    else ++State.Safe;
    UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] Outcome Region=%s Source=%s Encounter=%llu Result=%s Listeners=%d At=%.3f Day=%.5f LastHeard=%.3f LastHeardDay=%.5f RiskBefore=%.4f RiskAfter=%.4f"),
        *Region.ToString(), *GetNameSafe(Source.Get()), Encounter.Id, Result, Encounter.Listeners.Num(), Now, Day,
        Encounter.LastHeard, State.Risk.LastHeardDay, Before, After);
}

void UEcoDeerFootstepHabituation::EndBoundary()
{
    using namespace EcoDeerFootsteps;
    if (!bClockValid) return;
    for (const FDamage& Hit : PendingDamage)
    {
        if (FRegion* State = Regions.Find(Hit.Region))
        {
            if (FEncounter* Encounter = State->Encounters.Find(Hit.Source)) ApplyDamage(Hit, *Encounter);
        }
    }
    PendingDamage.Reset();

    for (auto& Entry : Regions)
    {
        FRegion& State = Entry.Value;
        TArray<TWeakObjectPtr<APlayerController>, TInlineAllocator<4>> Finished;
        for (const auto& Active : State.Encounters)
            if (!Active.Key.IsValid() || !Active.Key->GetPawn() || Now - Active.Value.LastHeard >= QuietSeconds)
                Finished.Add(Active.Key);
        Finished.Sort([&State](const auto& A, const auto& B) { return State.Encounters[A].Id < State.Encounters[B].Id; });
        for (const auto& Source : Finished) Close(Entry.Key, State, Source);
        for (auto It = State.AnchoredEvents.CreateIterator(); It; ++It)
            if (Now - It.Value() > QuietSeconds) It.RemoveCurrent();
    }
    for (auto It = DeerStates.CreateIterator(); It; ++It)
    {
        FDeer& Deer = It.Value();
        if (Now - Deer.LastVisit > QuietSeconds)
        {
            LogResult(Deer.Region, It.Key(), Deer, TEXT("Removed"));
            It.RemoveCurrent();
            continue;
        }
        Deer.Cues.Reset();
        for (auto Event = Deer.HeardEvents.CreateIterator(); Event; ++Event)
            if (Now - Event.Value() > QuietSeconds) Event.RemoveCurrent();
        // Keep a reaction ID for as long as its encounter remains open.
        const FRegion* Region = Regions.Find(Deer.Region);
        for (auto Reaction = Deer.ReactedEncounters.CreateIterator(); Reaction; ++Reaction)
        {
            bool bOpen = false;
            if (Region) for (const auto& Active : Region->Encounters) bOpen |= Active.Value.Id == Reaction.Key();
            if (!bOpen && Now - Reaction.Value() > QuietSeconds)
            {
                Deer.HeardGaits.Remove(Reaction.Key());
                Reaction.RemoveCurrent();
            }
        }
    }
}

void UEcoDeerFootstepHabituation::LogResult(FName Region, int64 Deer, FDeer& Listener, const TCHAR* Reason)
{
    if (Listener.Decision == 0) return;
    UE_LOG(LogTemp, Log, TEXT("[R7eFootstepHead] Result Epoch=%d At=%.3f Day=%.5f Region=%s Deer=%lld Encounter=%llu Decision=%llu Action=%s Reason=%s TargetCm=%.0f ActualCm=%.0f Food=%.6f MoveCost=%.6f HpLoss=%.3f"),
        Epoch, Now, Day, *Region.ToString(), Deer, Listener.Encounter, Listener.Decision, ActionName(Listener.Action),
        Reason, Listener.TargetCm, Listener.ActualCm, Listener.Food, Listener.Move, Listener.Damage);
    Listener.Decision = 0;
}

void UEcoDeerFootstepHabituation::SelectPolicy(FName Region, int64 Deer, FDeer& Listener, const FVector& Position,
    FName BlockReason, const EcoPolicyV3::FPolicyNetV3* Parent, const float* ParentObs, int32 ParentAction)
{
    using namespace EcoDeerFootsteps;
    FCue* Best = nullptr;
    float Strongest = 0.f;
    for (FCue& Cue : Listener.Cues)
    {
        if (!Cue.bOffersDecision || !Cue.Source.IsValid()) continue;
        const float Strength = FMath::Max(Cue.Strength[0], Cue.Strength[1]);
        if (!Best || Strength > Strongest || (Strength == Strongest && Cue.Event < Best->Event))
        {
            Best = &Cue;
            Strongest = Strength;
        }
    }
    if (!Best) return;
    for (FCue& Cue : Listener.Cues) Cue.bOffersDecision = false;
    const FString Source = GetNameSafe(Best->Source.Get());
    const FRegion& State = Regions.FindChecked(Region);
    const float Hearing[] = {Best->Strength[0], Best->Strength[1],
        float(FMath::Clamp(Best->Age / EcoFootstepHead::CueLifetimeSeconds, 0., 1.)), float(State.Risk.Read(Day, Initial))};
    if (!BlockReason.IsNone() || !Parent || !ParentObs)
    {
        UE_LOG(LogTemp, Log, TEXT("[R7eFootstepHead] Suppressed Epoch=%d At=%.3f Day=%.5f Region=%s Deer=%lld Source=%s Event=%llu Encounter=%llu Seen=%d Walk=%.4f Run=%.4f Age=%.4f Risk=%.4f R7e=%d Reason=%s"),
            Epoch, Now, Day, *Region.ToString(), Deer, *Source, Best->Event, Best->Encounter, Best->bSeen,
            Hearing[0], Hearing[1], Hearing[2], Hearing[3], ParentAction, *BlockReason.ToString());
        return;
    }
    LogResult(Region, Deer, Listener, TEXT("NewDecision"));
    float Hidden[EcoPolicyV3::kHiddenDim], Logits[EcoFootstepHead::ActionCount];
    EcoPolicyV3::ComputeHidden(*Parent, ParentObs, Hidden);
    const int32 Action = Head.Actor.Decide(Hidden, Hearing, Logits);
    Listener.Decision = NextDecision++;
    Listener.Action = Action;
    Listener.Food = Listener.Move = Listener.Damage = 0.;
    Listener.Encounter = Best->Encounter;
    Listener.Signal = Strongest;
    Listener.LastCue = Now;
    Listener.Started = Now;
    Listener.Gait = Hearing[1] > 0.f ? EcoNoise::EGait::Run : EcoNoise::EGait::Walk;
    Listener.Sound = Best->Sound;
    Listener.Start = Position;
    Listener.Away = (Position - Best->Sound).GetSafeNormal2D();
    Listener.TargetCm = EcoFootstepHead::TargetCm[Action];
    Listener.ActualCm = 0.;
    Listener.ScanStarted = -1.;
    Listener.bInReaction = Action != 0;
    Listener.Reason = FName(ActionName(Action));
    UE_LOG(LogTemp, Log, TEXT("[R7eFootstepHead] Decision Epoch=%d At=%.3f Day=%.5f Mode=%d Parent=%s Head=%s Region=%s Deer=%lld Source=%s Event=%llu Encounter=%llu Decision=%llu Seen=%d Walk=%.4f Run=%.4f Age=%.4f Risk=%.4f R7e=%d Logits=%.6f,%.6f,%.6f,%.6f Action=%s TargetCm=%.0f"),
        Epoch, Now, Day, PolicyMode, *ParentId, *Head.Id, *Region.ToString(), Deer, *Source, Best->Event, Best->Encounter, Listener.Decision,
        Best->bSeen, Hearing[0], Hearing[1], Hearing[2], Hearing[3], ParentAction, Logits[0], Logits[1], Logits[2], Logits[3], ActionName(Action), Listener.TargetCm);
}

EcoDeerFootsteps::FIntent UEcoDeerFootstepHabituation::Control(FName Region, int64 Deer, const FVector& Position,
    const FVector& Heading, FName BlockReason, const EcoPolicyV3::FPolicyNetV3* Parent, const float* ParentObs, int32 ParentAction)
{
    using namespace EcoDeerFootsteps;
    if (!bClockValid || PolicyMode == 0) return {};
    FDeer& Listener = DeerStates.FindOrAdd(Deer);
    if (Listener.Region != Region)
    {
        LogResult(Listener.Region, Deer, Listener, TEXT("RegionChanged"));
        Listener = {};
        Listener.Region = Region;
    }
    Listener.Position = Position;
    Listener.LastVisit = Now;
    const EPhase Previous = Listener.Phase;
    Listener.Phase = EPhase::None;
    if (UsesLearnedPolicy())
    {
        if (Listener.Decision && Now - Listener.LastCue >= 4. && !Listener.bInReaction)
            LogResult(Region, Deer, Listener, TEXT("ObservationEnded"));
        SelectPolicy(Region, Deer, Listener, Position, BlockReason, Parent, ParentObs, ParentAction);
    }
    if (!Listener.bInReaction) return {};
    if (!BlockReason.IsNone())
    {
        Listener.bInReaction = false;
        Listener.Reason = BlockReason;
        if (LogDetails.GetValueOnGameThread())
            UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] Yield Region=%s Deer=%lld Encounter=%llu Reason=%s"),
                *Region.ToString(), Deer, Listener.Encounter, *BlockReason.ToString());
        return {};
    }

    FVector Face = (Listener.Sound - Position).GetSafeNormal2D();
    if (Face.IsNearlyZero()) Face = Heading;
    if (Listener.Away.IsNearlyZero()) Listener.Away = -Face;
    const double Remaining = FMath::Max(0., Listener.TargetCm - Listener.ActualCm);
    static_assert(EcoFootstepHead::CueLifetimeSeconds == UEcoNoiseSubsystem::EventLifetime);
    FIntent Intent{EcoFootstepHead::ReactionPhase(Now, Listener.Started, Listener.LastCue, Remaining, Listener.ScanStarted),
        Face, 0., Listener.Gait};
    if (Intent.Phase == EPhase::None)
    {
        Listener.bInReaction = false;
        Listener.Reason = TEXT("ResumePolicy");
        UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] ReactionEnd Region=%s Deer=%lld Encounter=%llu Gait=%s TargetCm=%.0f ActualCm=%.0f"),
            *Region.ToString(), Deer, Listener.Encounter, GaitName(Listener.Gait), Listener.TargetCm, Listener.ActualCm);
        return {};
    }
    if (Intent.Phase == EPhase::Retreat)
    {
        Intent.Direction = Listener.Away;
        Intent.RemainingCm = Remaining;
        Intent.bFixedRunPace = !UsesLearnedPolicy() && Intent.Gait == EcoNoise::EGait::Run;
    }
    if (Intent.Phase == EPhase::Scan)
        Intent.Direction = Face.RotateAngleAxis(42. * FMath::Sin((Now - Listener.ScanStarted) * 7.), FVector::UpVector);
    Listener.Phase = Intent.Phase;
    Listener.Reason = TEXT("DirectFootstep");
    if (LogDetails.GetValueOnGameThread() && Previous != Intent.Phase)
        UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] Reaction Region=%s Deer=%lld Encounter=%llu Phase=%d Gait=%s At=%.3f TargetCm=%.0f ActualCm=%.0f"),
            *Region.ToString(), Deer, Listener.Encounter, int32(Intent.Phase), GaitName(Listener.Gait), Now, Listener.TargetCm, Listener.ActualCm);
    return Intent;
}

void UEcoDeerFootstepHabituation::Moved(FName Region, int64 Deer, const FVector& Position, double Food, double Move)
{
    if (FDeer* Listener = DeerStates.Find(Deer); Listener && Listener->Region == Region)
    {
        Listener->Position = Position;
        if (Listener->Decision != 0)
        {
            Listener->Food += Food;
            Listener->Move += Move;
        }
        if (Listener->Phase == EcoDeerFootsteps::EPhase::Retreat)
            Listener->ActualCm = FMath::Max(0., FVector::DotProduct(Position - Listener->Start, Listener->Away));
    }
}

EcoDeerFootsteps::EPhase UEcoDeerFootstepHabituation::Applied(FName Region, int64 Deer) const
{
    const FDeer* Listener = bClockValid ? DeerStates.Find(Deer) : nullptr;
    return Listener && Listener->Region == Region && Listener->LastVisit == Now ? Listener->Phase : EcoDeerFootsteps::EPhase::None;
}

FString UEcoDeerFootstepHabituation::Describe(FName Region, double CurrentDay) const
{
    using namespace EcoDeerFootsteps;
    const FRegion* State = Regions.Find(Region);
    const double Heard = State ? State->Risk.LastHeardDay : -1.;
    return FString::Printf(TEXT("%s | walk risk %.3f | safe %d damage %d excluded %d open %d | grace %.2f d retention %.0f%%"),
        *Region.ToString(), State ? State->Risk.Read(CurrentDay, Initial) : Initial, State ? State->Safe : 0,
        State ? State->Harm : 0, State ? State->Excluded : 0, State ? State->Encounters.Num() : 0,
        Heard < 0. ? 0. : FMath::Max(0., GraceDays - (CurrentDay - Heard)),
        State ? 100. * State->Risk.Retention(CurrentDay) : 100.);
}

void UEcoDeerFootstepHabituation::Dump() const
{
    const auto* Clock = GetWorld()->GetSubsystem<UEcoWorldClockSubsystem>();
    int32 CurrentEpoch = 0;
    double CurrentDay = 0.;
    if (!bClockValid || !Clock || !Clock->GetEcologyDaysAt(Clock->GetServerTime().ServerTimeSeconds, CurrentEpoch, CurrentDay)
        || CurrentEpoch != Epoch) return;
    UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] Snapshot At=%.3f Day=%.5f"), Clock->GetServerTime().ServerTimeSeconds, CurrentDay);
    for (TActorIterator<AEcologyRegion> It(GetWorld()); It; ++It)
        UE_LOG(LogTemp, Log, TEXT("[DeerFootsteps] %s"), *Describe(It->RegionId, CurrentDay));
}

void UEcoDeerFootstepHabituation::Draw(UCanvas* Canvas, APlayerController* Player)
{
    if (!ShowHud.GetValueOnGameThread() || !Canvas || !GEngine) return;
    if (!Player) Player = GetWorld()->GetFirstPlayerController();
    if (!Player || Player->GetWorld() != GetWorld() || !Player->IsLocalController() || !Player->GetPawn()) return;
    const auto* Clock = GetWorld()->GetSubsystem<UEcoWorldClockSubsystem>();
    int32 CurrentEpoch = 0;
    double CurrentDay = Day;
    const bool bValid = bClockValid && Clock && Clock->GetEcologyDaysAt(Clock->GetServerTime().ServerTimeSeconds, CurrentEpoch, CurrentDay)
        && CurrentEpoch == Epoch;
    const FVector Position = Player->GetPawn()->GetActorLocation();
    FName Region;
    for (TActorIterator<AEcologyRegion> It(GetWorld()); It; ++It)
        if (It->ContainsPosition(Position)) { Region = It->RegionId; break; }

    int64 Pin = 0;
    LexTryParseString(Pin, *SelectedDeer.GetValueOnGameThread());
    const FDeer* Selected = nullptr;
    int64 Id = 0;
    double Distance = TNumericLimits<double>::Max();
    for (const auto& Item : DeerStates)
    {
        if ((Pin > 0 && Pin != Item.Key) || (Pin <= 0 && !Region.IsNone() && Item.Value.Region != Region)) continue;
        const double Candidate = FVector::DistSquared2D(Position, Item.Value.Position);
        if (Candidate >= Distance) continue;
        Distance = Candidate;
        Selected = &Item.Value;
        Id = Item.Key;
    }
    UFont* Font = GEngine->GetSmallFont();
    Canvas->SetDrawColor(FColor::White);
    Canvas->DrawText(Font, bValid ? FString::Printf(TEXT("Deer footsteps | %s | ecology day %.3f"),
        PolicyStatus.IsEmpty() ? TEXT("Fixed rules") : *PolicyStatus, CurrentDay) : TEXT("Deer footsteps | clock paused"), 24.f, 80.f);
    if (!Region.IsNone()) Canvas->DrawText(Font, Describe(Region, CurrentDay), 24.f, 100.f);
    if (Selected)
    {
        const TCHAR* PhaseNames[] = {TEXT("Idle"), TEXT("Orient"), TEXT("Retreat"), TEXT("Scan")};
        Canvas->DrawText(Font, FString::Printf(TEXT("Deer %lld (%s) | encounter %llu | %s %.2f at %.2fs | %s / %s | retreat %.0f / %.0f cm"),
            Id, *Selected->Region.ToString(), Selected->Encounter, GaitName(Selected->Gait), Selected->Signal, Selected->LastCue,
            PhaseNames[uint8(Selected->Phase)], *Selected->Reason.ToString(), Selected->ActualCm, Selected->TargetCm), 24.f, 120.f);
        if (UsesLearnedPolicy())
            Canvas->DrawText(Font, ActionName(Selected->Action), 24.f, 140.f);
        const FVector Screen = Canvas->Project(Selected->Position + FVector(0, 0, 185.));
        if (Screen.Z > 0.) Canvas->DrawText(Font, FString::Printf(TEXT("Deer %lld"), Id), float(Screen.X), float(Screen.Y));
    }
}
