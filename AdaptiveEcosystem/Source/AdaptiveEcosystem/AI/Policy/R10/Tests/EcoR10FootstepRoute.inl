// Controlled native movement on the scanned island. Two copies consume the same emitted event.
static bool RunFootstepRouteQA(const FEcoR10DemoState& Initial, UWorld& World)
{
    auto* Regions = World.GetSubsystem<UEcologyWorldSubsystem>();
    auto* Noise = World.GetSubsystem<UEcoNoiseSubsystem>();
    auto* PC = World.GetFirstPlayerController();
    if (!Regions || !Noise || !PC || !PC->GetPawn()) return false;
    // Deterministic labeled receipts exercise the outcome channel without treating
    // absence of live R10 player damage telemetry as evidence of safety.
    FR10FootstepMemory Probe;
    const FObjectKey Player(PC);
    const FName From(TEXT("Riverbank")), To(TEXT("Highland"));
    Probe.Advance(65,0.);
    Probe.Hear(Player,From,1,0.,100);
    Probe.Hear(Player,To,1,1.,101);
    if (Probe.Confirm(66,Player,100,FR10FootstepMemory::EOutcome::Harm)
        || Probe.Confirm(65,Player,101,FR10FootstepMemory::EOutcome::Harm)) return false;
    for (int Retry=0; Retry<2; ++Retry)
        if (!Probe.Confirm(65,Player,100,FR10FootstepMemory::EOutcome::Harm)) return false;
    Probe.Advance(65,4.);
    if (!Probe.Regions.Contains(From) || Probe.Regions.Contains(To) || Probe.Regions[From][1].Risk(4.) != .75) return false;
    Probe.Hear(Player,To,1,5.,102);
    if (!Probe.Confirm(65,Player,102,FR10FootstepMemory::EOutcome::Safe)) return false;
    Probe.Advance(65,8.);
    if (Probe.Regions[To][1].Risk(8.) != .25) return false;
    Probe.Advance(66,9.);
    if (!Probe.Regions.IsEmpty()) return false;

    FEcoR10DemoState A = Initial, B = Initial;
    EcoR10::FWorldConfig Config;
    Config.Map = Initial.World.Map();
    Config.Species = Initial.Species;
    Config.Seed = Initial.Seed;
    Config.Respawn = true;
    for (int Sp=0; Sp<int(Config.Species.size()); ++Sp)
        Config.Roster.push_back({Sp,Initial.Start,Initial.Cap});
    std::string Error;
    if (!A.World.Init(Config,&Error) || !B.World.Init(Config,&Error)) return false;
    auto& W = A.World;
    int32 Slot = 0;
    while (Slot < W.NumSlots() && (!W.Alive[Slot] || W.P(Slot).Id != "golden_eagle")) ++Slot;
    if (Slot == W.NumSlots()) return false;
    // Synthetic head exercises bounded residuals in both execution modes.
    // It is local to the test copies and never installed as a species model.
    int32 Changed = 0;
    const int64 Uid = W.Uid[Slot];
    const FVector Start(36500,34800,0), End(50700,49500,0);
    for (auto* S : {&A, &B})
    {
        auto& Body = S->World;
        auto& TestHead = S->HearingHeads[Body.Sp[Slot]];
        TestHead.Weights.Init(0,24*FR10HearingHead::RowSize);
        TestHead.Limit = 16.f;
        TestHead.Weights[EcoR10::ActWatch*FR10HearingHead::RowSize+24] = 16.f;
        Body.X[Slot] = (Start.X-S->X0)/100.;
        Body.Y[Slot] = (Start.Y-S->Y0)/100.;
        if (!Body.Inside(Body.X[Slot], Body.Y[Slot]) || !Body.Inside((End.X-S->X0)/100., (End.Y-S->Y0)/100.)) return false;
        Body.Airborne[Slot] = 1;
        Body.Z[Slot] = 8.;
    }
    const FName River(TEXT("Riverbank")), Hill(TEXT("Highland"));
    int32 Phase = 0, Heard = 0, Last = -100;
    for (int32 Step = 0; Step < 1200; ++Step)
    {
        if (!W.Alive[Slot] || W.Uid[Slot] != Uid) return false;
        FVector Pos(A.X0+100.*W.X[Slot], A.Y0+100.*W.Y[Slot], A.Z0+100.*W.DisplayZ(Slot));
        auto* R = Regions->FindRegionAtPosition(Pos);
        FName Id = R ? R->RegionId : NAME_None;
        const FName Wanted = Phase == 1 ? Hill : River;
        if (Step % 100 == 0) UE_LOG(LogEcoR10Demo, Display, TEXT("RouteQA step=%d phase=%d xyz=%s id=%s"),Step,Phase,*Pos.ToString(),*Id.ToString());
        if (Id == Wanted && Step-Last >= 14)
        {
            if (Phase == 2)
            {
                const auto& Memory = A.Footsteps[Slot].Regions;
                const auto* RM = Memory.Find(River);
                const auto* HM = Memory.Find(Hill);
                if (!RM || !HM || !RM->Contains(1) || !HM->Contains(1)) return false;
                UE_LOG(LogEcoR10Demo, Display, TEXT("RouteQA uid=%lld seed=%llu decisions=%d river=%d hill=%d riverE=%.9g hillE=%.9g"),
                    Uid,A.Seed,Step,(*RM)[1].Encounters,(*HM)[1].Encounters,(*RM)[1].Read(Step*EcoR10DemoImpl::kDecisionS),(*HM)[1].Read(Step*EcoR10DemoImpl::kDecisionS));
                UE_LOG(LogEcoR10Demo,Display,TEXT("RouteQA synthetic head changed %d selected actions"),Changed);
                return Changed>0 && (*RM)[1].Encounters == 5 && (*HM)[1].Encounters == 1;
            }
            if (!Noise->ReportPlayerFootstep(Pos,1,200,0.8f,*PC->GetPawn(),EcoNoise::EGait::Walk)) return false;
            Last = Step;
            if (++Heard == (Phase == 0 ? 5 : 1)) { ++Phase; Heard = 0; }
        }
        for (auto* S : {&A,&B})
        {
            auto& Body = S->World;
            const int32 N = Body.NumSlots();
            Body.PrepareObservationFrame(S->ObservationFrame,true);
            CollectFootsteps(*S,World,1);
            S->Obs.resize(size_t(N)*EcoR10::kObsDim);
            S->Actions.assign(N,EcoR10::ActWatch);
            EcoR10DemoImpl::RunSlotRanges(TEXT("RouteObserve"),N,S==&B,[&](int32 L,int32 H){
                Body.ObserveRange(S->ObservationFrame,L,H,S->Obs.data());
            });
            EcoR10DemoImpl::RunSlotRanges(TEXT("RouteDecide"),N,S==&B,[&](int32 L,int32 H){
                DecideHearingRange(*S,L,H,true);
            });
        }
        if (A.Actions != B.Actions || A.Obs != B.Obs) return false;
        if (A.HearingInputs[Slot].Strength > 0)
        {
            auto Original = A.Actions;
            EcoR10::DecideRange(W,A.BrainBySpecies,A.Obs,A.Seed,W.Decisions,Slot,Slot+1,Original);
            Changed += Original[Slot] != A.Actions[Slot];
        }
        for (int32 I=0; I<A.Footsteps.Num(); ++I)
        {
            const auto& Left=A.Footsteps[I].Regions;
            const auto& Right=B.Footsteps[I].Regions;
            if (Left.Num()!=Right.Num()) return false;
            for (const auto& Item : Left)
            {
                auto* Other=Right.Find(Item.Key);
                if (!Other || Other->Num()!=Item.Value.Num()) return false;
                for (const auto& Entry : Item.Value)
                {
                    auto* C=Other->Find(Entry.Key);
                    if (!C || C->Exposure!=Entry.Value.Exposure || C->Updated!=Entry.Value.Updated || C->HarmEvidence!=Entry.Value.HarmEvidence || C->OutcomeEvidence!=Entry.Value.OutcomeEvidence || C->Encounters!=Entry.Value.Encounters) return false;
                }
            }
        }
        const FVector Target = Phase == 1 ? End : Start;
        const double Turn = FMath::Atan2(Target.Y-Pos.Y,Target.X-Pos.X)-FMath::Atan2(W.Hy[Slot],W.Hx[Slot]);
        const int Direction = (FMath::RoundToInt(Turn/(PI/4.))+16)%8;
        for (auto* S : {&A,&B})
        {
            S->Actions[Slot] = FVector::Dist2D(Target,Pos)<300. ? EcoR10::ActWatch : EcoR10::ActFast0+Direction;
            S->World.Step(S->Actions.data());
            ++S->Decisions;
        }
    }
    return false;
}
