#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "AI/Policy/EcoDeerFootstepHabituation.h"
#include "AI/Policy/EcoV3Brain.h"
#include "EcoTestWorld.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "World/EcoWorldClockSubsystem.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEcoDeerFootstepRiskTest, "AdaptiveEcosystem.DeerFootsteps.Risk",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEcoDeerFootstepRiskTest::RunTest(const FString&)
{
    using namespace EcoDeerFootsteps;
    using EcoNoise::EGait;
    constexpr double FirstDay = .78;
    FRisk Risk;
    FRisk Dangerous;
    for (int32 I = 0; I < 5; ++I)
    {
        Risk.Hear(FirstDay, DefaultRisk);
        Dangerous.Hear(FirstDay, DefaultRisk);
        Risk.Learn(FirstDay, DefaultRisk, DefaultLearningRate, false);
        Dangerous.Learn(FirstDay, DefaultRisk, DefaultLearningRate, I == 4);
    }
    const double Familiar = Risk.Read(FirstDay, DefaultRisk);
    TestTrue(TEXT("Five safe encounters follow the learning curve"),
        FMath::IsNearlyEqual(Familiar, DefaultRisk * FMath::Pow(1. - DefaultLearningRate, 5.)));
    TestEqual(TEXT("Familiar walk reaches zero target"), RetreatCm(EGait::Walk, Familiar), 0.);
    TestTrue(TEXT("Damage raises the next walking retreat"),
        RetreatCm(EGait::Walk, Dangerous.Read(FirstDay, DefaultRisk)) > RetreatCm(EGait::Walk, Familiar));
    TestEqual(TEXT("Run target is independent of risk"), RetreatCm(EGait::Run, Familiar), RetreatCm(EGait::Run, DefaultRisk));
    TestEqual(TEXT("Three ecology days retain all deviation"), Risk.Retention(FirstDay + 3.), 1.);
    TestEqual(TEXT("Six days retain half"), Risk.Retention(FirstDay + 6.), .5);
    TestEqual(TEXT("Nine days retain one quarter"), Risk.Retention(FirstDay + 9.), .25);
    const double Half = Risk.Read(FirstDay + 6., DefaultRisk);
    Risk.Hear(FirstDay + 6., DefaultRisk);
    TestEqual(TEXT("A new run refreshes the grace period with the remaining memory"), Risk.Read(FirstDay + 6., DefaultRisk), Half);
    TestEqual(TEXT("New grace period"), Risk.Read(FirstDay + 9., DefaultRisk), Half);
    Risk.Learn(FirstDay + 6.01, DefaultRisk, DefaultLearningRate, false);
    TestTrue(TEXT("A late settlement keeps the last hearing anchor"), FMath::IsNearlyEqual(Risk.LastHeardDay, FirstDay + 6.));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEcoDeerFootstepEncounterTest, "AdaptiveEcosystem.DeerFootsteps.Encounter",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEcoDeerFootstepEncounterTest::RunTest(const FString&)
{
    using EcoNoise::EGait;
    using EcoDeerFootsteps::EPhase;
    EcoTest::FScopedTestWorld Scope;
    if (!TestNotNull(TEXT("World"), Scope.World)) return false;
    auto* Clock = Scope.World->GetSubsystem<UEcoWorldClockSubsystem>();
    auto* Learning = Scope.World->GetSubsystem<UEcoDeerFootstepHabituation>();
    if (!TestNotNull(TEXT("Clock"), Clock) || !TestNotNull(TEXT("Learning"), Learning)) return false;
    auto* PlayerA = Scope.World->SpawnActor<APlayerController>();
    auto* PlayerB = Scope.World->SpawnActor<APlayerController>();
    if (!PlayerA || !PlayerB) return false;
    PlayerA->SetPawn(Scope.World->SpawnActor<APawn>());
    PlayerB->SetPawn(Scope.World->SpawnActor<APawn>());
    TestTrue(TEXT("Clock starts"), Clock->StartClock(1, 10., 20.));
    int32 Epoch = 0;
    double Day = 0.;
    TestTrue(TEXT("Clock returns a fractional day during the night"), Clock->GetEcologyDaysAt(21., Epoch, Day));
    TestEqual(TEXT("Both phases contribute to one day"), Day, .7);
    TestEqual(TEXT("Server epoch propagated"), Epoch, 1);
    const FName A(TEXT("A")), B(TEXT("B"));
    const FVector Sound(400, 0, 0);
    const FVector Position = FVector::ZeroVector;
    auto Hear = [&](FName Region, int64 Deer, APlayerController* Player, uint64 Id, EGait Gait)
    {
        Learning->Hear(Region, Deer, Player, Id, Gait, .4f, Sound, Position, false);
    };

    TestTrue(TEXT("Boundary has a valid clock"), Learning->BeginBoundary(1.));
    Hear(A, 1, PlayerA, 1, EGait::Walk);
    Hear(A, 2, PlayerA, 1, EGait::Walk);
    Hear(A, 3, PlayerB, 2, EGait::Walk);
    TestTrue(TEXT("Direct listening deer orients"), Learning->Control(A, 1, Position, FVector::ForwardVector, NAME_None).Phase == EPhase::Orient);
    TestTrue(TEXT("Other regional deer has no cue"), Learning->Control(A, 9, Position, FVector::ForwardVector, NAME_None).Phase == EPhase::None);
    Learning->EndBoundary();

    Learning->BeginBoundary(1.5);
    Hear(A, 1, PlayerA, 1, EGait::Walk);
    Hear(A, 2, PlayerA, 1, EGait::Walk);
    Learning->Damage(A, 2, PlayerA, 1.5);
    Learning->Damage(A, 2, PlayerA, 1.5);
    Learning->Damage(A, 3, PlayerA, 1.5);
    Learning->EndBoundary();
    Learning->BeginBoundary(4.);
    Learning->EndBoundary();
    if (!TestTrue(TEXT("Region A was sampled"), Learning->Regions.Contains(A))) return false;
    const auto& RegionA = Learning->Regions.FindChecked(A);
    TestEqual(TEXT("Two listeners, duplicate sound and duplicate hits yield one damage outcome"), RegionA.Harm, 1);
    TestEqual(TEXT("The other player yields one independent safe encounter"), RegionA.Safe, 1);
    TestTrue(TEXT("The duplicate never refreshed hearing"), FMath::IsNearlyEqual(RegionA.Risk.LastHeardDay, 1. / 30.));
    TestFalse(TEXT("No remote learning in region B"), Learning->Regions.Contains(B));

    Learning->BeginBoundary(5.);
    Hear(B, 5, PlayerA, 3, EGait::Walk);
    Hear(B, 5, PlayerA, 4, EGait::Run);
    const auto Run = Learning->Control(B, 5, Position, FVector::ForwardVector, NAME_None);
    TestTrue(TEXT("Run escalates an existing walk"), Run.Gait == EGait::Run && Run.Phase == EPhase::Orient);
    TestTrue(TEXT("A predator escape keeps control"),
        Learning->Control(B, 5, Position, FVector::ForwardVector, TEXT("NativeEscape")).Phase == EPhase::None);
    Learning->EndBoundary();
    Learning->BeginBoundary(8.);
    Learning->EndBoundary();
    if (!TestTrue(TEXT("Region B was sampled"), Learning->Regions.Contains(B))) return false;
    TestEqual(TEXT("Mixed gait never trains walking"), Learning->Regions.FindChecked(B).Excluded, 1);

    Learning->BeginBoundary(9.);
    Hear(B, 5, PlayerA, 5, EGait::Walk);
    PlayerA->SetPawn(nullptr);
    Learning->EndBoundary();
    TestEqual(TEXT("Disconnect cancels a potential safe sample"), Learning->Regions.FindChecked(B).Excluded, 2);
    Learning->ResetSession();
    TestTrue(TEXT("Session reset discards temporary learning"), Learning->Regions.IsEmpty());

    PlayerA->SetPawn(Scope.World->SpawnActor<APawn>());
    Learning->PolicyMode = 2;
    Learning->Head.Actor.B1[2] = 1.f;
    const auto Parent = FEcoV3BrainRegistry::Default();
    const float Obs[24]{};
    Learning->BeginBoundary(12.);
    Learning->Hear(A, 1, PlayerA, 10, EGait::Walk, .4f, Sound, Position, false, .2);
    Learning->Hear(A, 1, PlayerA, 11, EGait::Run, .6f, Sound, Position, false, .1);
    Hear(A, 1, PlayerB, 12, EGait::Walk);
    const auto& Listener = Learning->DeerStates.FindChecked(1);
    TestEqual(TEXT("Independent senders enter one deer boundary"), Listener.Cues.Num(), 2);
    TestEqual(TEXT("Walk and run survive the same batch"), Listener.Cues[0].Strength[0], .4f);
    TestEqual(TEXT("Uses both direct gait channels"), Listener.Cues[0].Strength[1], .6f);
    const auto Learned = Learning->Control(A, 1, Position, FVector::ForwardVector, NAME_None, &Parent->Net, Obs, 0);
    TestTrue(TEXT("Learned action orients first"), Learned.Phase == EPhase::Orient);
    TestEqual(TEXT("Strongest sender selected once"), Listener.Decision, uint64(1));
    TestEqual(TEXT("Short actor output sets the short target"), Listener.TargetCm, 200.);
    Learning->Control(A, 1, Position, FVector::ForwardVector, NAME_None, &Parent->Net, Obs, 0);
    TestEqual(TEXT("Repeated control in the boundary reuses the decision"), Listener.Decision, uint64(1));
    Learning->EndBoundary();
    Learning->BeginBoundary(12.5);
    Hear(A, 1, PlayerA, 14, EGait::Run);
    const auto Retreat = Learning->Control(A, 1, Position, FVector::ForwardVector, NAME_None, &Parent->Net, Obs, 0);
    TestTrue(TEXT("A learned run cue requests common walk pace"), Retreat.Phase == EPhase::Retreat && !Retreat.bFixedRunPace);
    TestEqual(TEXT("Repeated run skips a second decision"), Listener.Decision, uint64(1));
    Hear(A, 2, PlayerB, 15, EGait::Walk);
    Learning->Control(A, 2, Position, FVector::ForwardVector, TEXT("NativeEscape"), &Parent->Net, Obs, 1);
    TestEqual(TEXT("Predator escape prevents actor sampling"), Learning->DeerStates.FindChecked(2).Decision, uint64(0));
    Learning->EndBoundary();
    return true;
}
#endif
