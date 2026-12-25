// Compiled with the demo implementation to exercise its actual StepSim and private state.
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEcoR10ParallelStepTest, "Eco.R10.Parallel.StepParityAndTiming",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEcoR10ParallelStepTest::RunTest(const FString&)
{
    constexpr uint64 Seed = 12345;
    UWorld* Outer = NewObject<UWorld>();
    UEcoR10DemoSubsystem* Demos[2] = {NewObject<UEcoR10DemoSubsystem>(Outer), NewObject<UEcoR10DemoSubsystem>(Outer)};
    FString LoadError;
    for (auto* Demo : Demos)
    {
        Demo->State = MakeShared<FEcoR10DemoState>();
        auto& S = *Demo->State;
        S.Dir = FPaths::Combine(FPaths::ProjectDir(), TEXT("EcoBrains/R10"));
        S.Seed = Seed;
        if (!Demo->LoadInputs(LoadError)) { AddError(LoadError); return false; }
        if (!TestEqual(TEXT("species"), int32(S.Species.size()), 16)) return false;
        for (const auto* Brain : S.BrainBySpecies)
            if (!TestNotNull(TEXT("learned brain"), Brain)) return false;
    }
    EcoR10Demo::FR10Scan Scan;
    Scan.W = Scan.H = 150;
    Scan.CellM = 2;
    const int Cells = Scan.W * Scan.H;
    Scan.Ground.assign(Cells, 0);
    Scan.WaterSurf.assign(Cells, std::numeric_limits<float>::quiet_NaN());
    std::fill_n(Scan.WaterSurf.begin(), Cells / 4, 2.f);
    Scan.Canopy.assign(Cells, 0);
    Scan.Bush.assign(Cells, 0);
    Scan.Block.assign(Cells, 0);
    Scan.Rock.assign(Cells, 0);
    EcoR10::FWorldConfig Config;
    Config.Seed = Seed;
    Config.Species = Demos[0]->State->Species;
    EcoR10Demo::FR10MapCounts Counts;
    std::string Error;
    if (!EcoR10Demo::BuildLayers(Scan, Seed, 4, Config.Map, Counts, &Error))
    {
        AddError(UTF8_TO_TCHAR(Error.c_str()));
        return false;
    }
    const auto SameEvent = [](const EcoR10::FEvent& A, const EcoR10::FEvent& B)
    {
        return A.Kind == B.Kind && A.A == B.A && A.B == B.B && A.Cause == B.Cause
            && A.X == B.X && A.Y == B.Y && A.UidA == B.UidA && A.UidB == B.UidB && A.Value == B.Value;
    };
    for (const int Slots : {32, 128, 512, 1024, 63, 64, 65})
    {
        const bool Edge = Slots >= 63 && Slots <= 65;
        Config.Seed = Edge ? 54321 : Seed;
        Config.Roster.clear();
        for (int Sp = 0; Sp < 16; ++Sp)
        {
            const int Cap = Slots / 16 + (Sp < Slots % 16);
            Config.Roster.push_back({Sp, Slots == 63 ? 0 : Edge ? Cap - 1 : Cap, Cap});
        }
        for (auto* Demo : Demos)
        {
            auto& S = *Demo->State;
            S.Seed = Config.Seed;
            S.Decisions = 0;
            if (Edge) S.BrainBySpecies[0] = nullptr;
            S.Births.Init(0, 16);
            S.Bites.Init(0, 16);
            for (auto& ByCause : S.DeathBy) ByCause.Init(0, 16);
            if (!S.World.Init(Config, &Error)) { AddError(UTF8_TO_TCHAR(Error.c_str())); return false; }
            if (Edge)
            {
                std::fill(S.World.X.begin(), S.World.X.end(), 100.);
                std::fill(S.World.Y.begin(), S.World.Y.end(), 100.);
            }
        }
        TArray<double> Observe[2], Decide[2], Total[2];
        for (int Decision = 0; Decision < 60; ++Decision)
        {
            for (int Pass = 0; Pass < 2; ++Pass)
            {
                const int Index = (Pass + Decision) % 2;
                const int Mode = Index == 0 ? 0 : Edge ? 1 + Decision % 3 : 3;
                FEcoR10PhaseTiming Timing;
                const double Start = FPlatformTime::Seconds();
                Demos[Index]->StepSim(Mode, &Timing);
                const double Milliseconds = (FPlatformTime::Seconds() - Start) * 1000.;
                if (Decision >= 5)
                {
                    Observe[Index].Add(Timing.ObserveMs);
                    Decide[Index].Add(Timing.DecideMs);
                    Total[Index].Add(Milliseconds);
                }
            }
            const auto& A = *Demos[0]->State;
            const auto& B = *Demos[1]->State;
            if (A.Obs.size() != B.Obs.size() || FMemory::Memcmp(A.Obs.data(), B.Obs.data(), A.Obs.size()*sizeof(float))
                || A.Actions != B.Actions || A.World.Z != B.World.Z || A.World.Hp != B.World.Hp || A.World.X != B.World.X || A.World.Y != B.World.Y
                || A.World.E != B.World.E || A.World.Uid != B.World.Uid || A.World.Alive != B.World.Alive
                || A.Births != B.Births || A.Bites != B.Bites
                || !std::equal(A.World.Events.begin(), A.World.Events.end(), B.World.Events.begin(), B.World.Events.end(), SameEvent))
            {
                AddError(FString::Printf(TEXT("Parity mismatch slots=%d decision=%d"), Slots, Decision));
                return false;
            }
        }
        if (Edge) continue;
        for (int Mode = 0; Mode < 2; ++Mode)
        {
            Observe[Mode].Sort();
            Decide[Mode].Sort();
            Total[Mode].Sort();
            const int Middle = Total[Mode].Num() / 2;
            const int Tail = FMath::CeilToInt(.95 * Total[Mode].Num()) - 1;
            UE_LOG(LogEcoR10Demo, Display, TEXT("R10Bench slots=%d mode=%s observe_ms=%.4f infer_ms=%.4f step_ms=%.4f step_p95_ms=%.4f"),
                Slots, Mode ? TEXT("parallel") : TEXT("serial"), Observe[Mode][Middle], Decide[Mode][Middle], Total[Mode][Middle], Total[Mode][Tail]);
        }
    }
    return true;
}
