// Training adapter around the same portable Native v3 Step used by Mass.
#include "EcoFootstepHeadInference.h"
#include "EcoWorldV3.h"

namespace W = EcoWorldV3;
namespace R = EcoRepertoireV3;
namespace H = EcoFootstepHead;
namespace P = EcoPolicyV3;

namespace
{
    struct FScenario
    {
        double Distance, Lateral, Gain, Weather, Age, Energy, Heading, Reach, Follow;
        int Gait, Attack, Occluded, Seed, Wolf;
    };

    struct FResult
    {
        double Food, Move, Damage, Death, Reward, Retreat, Hp, X, Y, Energy;
        int Steps, Request, Executed, HeardWalk, HeardRun, Blocked;
        float Parent[24];
        float Hearing[4];
    };

    struct FEncounter
    {
        W::FWorldState World;
        R::FRepState Rep{};
        W::FHerbDecision Decision{};
        W::FHerbBody Body{};
        W::FHerbPerception Perception{};
        R::FControlOutput Control{};
        W::FHerbView View{&Rep, &Decision, &Body, &Perception, &Control};
        W::FThreatAgent Wolf{};
        W::FThreatAgent* Threat = &Wolf;
        W::FStepHooks Hooks{};
        const P::FPolicyNetV3 Net;
        FScenario Scenario{};
        R::FVec2 Player{}, Origin{}, Away{};
        double Risk = 0., HP = 100., Start = 0., LastCue = -1., Scan = -1.;
        double Actual = 0., Target = 0., DistanceSinceStep = 0., AttackAt = 0.;
        int Tick = 0, Action = 0, Heard = 0, Pending = 0, Decisions = 0;
        bool Reacting = false, Retreating = false, Swung = false, Finished = false, Rule = false, Prepared = false;

        explicit FEncounter(const float* Weights)
            : Net{24, Weights, Weights + 1536, Weights + 1600, Weights + 5696,
                Weights + 5760, Weights + 6080}
        {
            Hooks.User = this;
            Hooks.HerbControl = [](void* User, std::int32_t, const W::FHerbView& Deer)
            {
                static_cast<FEncounter*>(User)->Apply(Deer);
            };
        }

        double Now() const { return Tick * R::kStepSeconds; }

        void Reset(const FScenario& Input, double WalkRisk)
        {
            Scenario = Input;
            Risk = WalkRisk;
            W::FWorldConfig Config;
            Config.WorldSize = 24.;
            Config.Seed = Input.Seed;
            Config.NumHerbivores = 1;
            Config.bEcosystemLife = true;
            Config.DayPeriod = 0;
            Config.WildFlight.bEnabled = Config.WildFlight.bRoute = true;
            Config.WorldAllowed[R::kFreeze] = Config.WorldAllowed[R::kSleep] = 0;
            W::InitWorld(World, Config);
            const std::uint8_t Allowed[] = {1, 1, 1, 0, 0};
            W::SetModelAllowed(World, Allowed);
            W::SetModelObsDim(World, 24);
            W::SetModelRoute(World, true);
            W::SetModelFleeGate(World, true);
            for (size_t I = 0; I < World.Food.Food.size(); ++I)
                World.Food.Food[I] = World.Food.Cap[I] = .65;
            W::AdoptHerb(World, View, {12., 12.}, {std::cos(Input.Heading), std::sin(Input.Heading)}, R::MakeAgentKey(1, 0));
            Body.Energy = Input.Energy;
            if (Input.Wolf)
                W::AdoptThreat(World, Wolf, EcoThreatV3::MakeChaserSpec(1., false, false, World.ThreatCfg),
                    12., 14., 0., -1.);
            W::ObserveAndDecideAll(World, &View, 1, &Threat, Input.Wolf, Net);
            Player = {12. - R::CmToUnits(Input.Distance), 12. + R::CmToUnits(Input.Lateral)};
            HP = 100.;
            Tick = Action = Heard = Pending = Decisions = 0;
            LastCue = Scan = -1.;
            Start = Actual = Target = DistanceSinceStep = 0.;
            Retreating = Reacting = Swung = Finished = Rule = Prepared = false;
            const bool Run = Input.Gait == 2;
            AttackAt = std::max(.45, (std::hypot(Input.Distance, Input.Lateral) - 175.)
                / (Run ? 900. : 360.)) + Input.Follow;
        }

        float Receive(bool Run) const
        {
            const double Distance = R::UnitsToCm(std::hypot(Player.X - Body.Pos.X, Player.Y - Body.Pos.Y));
            const double Range = (Run ? 2350. : 1900.) * Scenario.Weather * (Scenario.Occluded ? .52 : 1.);
            const double Strength = (Run ? .70 : .42) * Scenario.Gain * std::max(0., 1. - Distance / Range);
            return Strength >= .075 ? float(std::min(Strength, 1.)) : 0.f;
        }

        void Apply(const W::FHerbView& Deer)
        {
            Retreating = false;
            if (!Reacting) return;
            if (Deer.Decision->KeepActive == W::kKeepPanic || Deer.Rep->Behavior == R::kFlee)
            {
                Reacting = false;
                return;
            }
            const double Remaining = std::max(0., Target - Actual);
            const H::EPhase Phase = H::ReactionPhase(Now(), Start, LastCue, Remaining, Scan);
            if (Phase == H::EPhase::None)
            {
                Reacting = false;
                return;
            }
            Retreating = Phase == H::EPhase::Retreat;
            const int Gait = Retreating ? (Rule && Action == 3 ? R::kGaitRun : R::kGaitWalk) : R::kGaitStop;
            Deer.Control->Gait = Gait;
            Deer.Control->EatMult = 0.;
            Deer.Control->bStill = !Retreating;
            Deer.Control->bCrouch = false;
            Deer.Control->DrainMult = World.RepCfg.GaitDrain[Gait];
            Deer.Control->Velocity = {};
            if (Retreating)
                Deer.Control->Velocity = R::Scale(Away, std::min(R::CmToUnits(Remaining),
                    World.RepCfg.HerbSpeed * World.RepCfg.GaitSpeed[Gait]));
            else
            {
                const R::FVec2 Face = R::Normalize(R::Sub(Player, Deer.Body->Pos));
                const double Angle = Phase == H::EPhase::Scan ? .7330382858 * std::sin((Now() - Scan) * 7.) : 0.;
                Deer.Control->bHasFace = true;
                Deer.Control->Face = {Face.X * std::cos(Angle) - Face.Y * std::sin(Angle),
                    Face.X * std::sin(Angle) + Face.Y * std::cos(Angle)};
            }
        }

        void Commit(int Selected)
        {
            Action = Selected;
            Rule = Selected == 4;
            const bool Run = (Pending & 2) != 0;
            if (Rule)
            {
                Target = Run ? 530. : 410. * std::clamp((Risk - .13) / (.72 - .13), 0., 1.);
                Action = Run ? 3 : 1;
            }
            else Target = H::TargetCm[Selected];
            Reacting = Selected != 0;
            Origin = Body.Pos;
            Away = R::Normalize(R::Sub(Origin, Player));
            Actual = 0.;
            Start = Now();
            Scan = -1.;
            ++Decisions;
            Pending = 0;
        }

        int Advance(int Selected, const double* Weights, double Gamma, bool UseHook, FResult& Out)
        {
            Out = {};
            if (Finished) return 0;
            if (Pending) Commit(Selected);
            double Discount = 1.;
            const int MaximumSteps = 68;
            while (Tick < MaximumSteps)
            {
                const bool Run = Scenario.Gait == 2 || (Scenario.Gait == 3 && Tick >= 8);
                const double Speed = R::CmPerSecToUnitsPerStep(Run ? 900. : 360.);
                if (!Prepared && Scenario.Gait && Tick < 18 && (!Scenario.Attack || !Swung))
                {
                    const R::FVec2 Aim{12., 12.};
                    const auto ToAim = R::Sub(Aim, Player);
                    const double Travel = Scenario.Attack ? std::clamp(std::hypot(ToAim.X, ToAim.Y) - R::CmToUnits(175.), 0., Speed) : Speed;
                    Player = R::Add(Player, Scenario.Attack ? R::Scale(R::Normalize(ToAim), Travel) : R::FVec2{Travel, 0.});
                    DistanceSinceStep += R::UnitsToCm(Travel);
                    const double Stride = Run ? 220. : 140.;
                    if (Tick == 0 || DistanceSinceStep >= Stride)
                    {
                        DistanceSinceStep = std::fmod(DistanceSinceStep, Stride);
                        const float Signal = Receive(Run);
                        if (Signal > 0.f)
                        {
                            LastCue = Now();
                            const int Bit = Run ? 2 : 1;
                            const bool IsDecision = !Heard || (Run && !(Heard & 2));
                            Heard |= Bit;
                            if (IsDecision && (Scenario.Wolf || Body.DeathCause != W::kDeathNone))
                                ++Out.Blocked;
                            else if (IsDecision)
                            {
                                Pending = Bit;
                                float Buffer[P::kMaxObsDim];
                                const float* ParentInput = W::Detail::NetInputOf(Perception, 24, Buffer);
                                std::copy_n(ParentInput, 24, Out.Parent);
                                Out.Hearing[Run ? 1 : 0] = Signal;
                                Out.Hearing[2] = float(std::clamp(Scenario.Age / H::CueLifetimeSeconds, 0., 1.));
                                Out.Hearing[3] = float(Risk);
                                Prepared = true;
                                break;
                            }
                        }
                    }
                }
                double Damage = 0.;
                if (Scenario.Attack && !Swung && Now() >= AttackAt)
                {
                    Swung = true;
                    const double Gap = R::UnitsToCm(std::hypot(Player.X - Body.Pos.X, Player.Y - Body.Pos.Y));
                    if (Gap <= Scenario.Reach && !Scenario.Occluded)
                    {
                        Damage = std::min(HP, 30.);
                        HP -= Damage;
                        Reacting = false;
                    }
                }
                W::Step(World, &View, 1, &Threat, Scenario.Wolf, Net, UseHook ? &Hooks : nullptr);
                if (Retreating)
                {
                    const R::FVec2 Moved = R::Sub(Body.Pos, Origin);
                    Actual = std::max(0., Moved.X * Away.X + Moved.Y * Away.Y) * R::kUnitCm;
                    Out.Retreat = std::max(Out.Retreat, Actual);
                }
                const double Move = std::max(0., R::DrainAmount(Control.DrainMult - World.RepCfg.GaitDrain[R::kGaitStop], World.RepCfg));
                const bool Dead = HP <= 0. || Body.DeathCause != W::kDeathNone;
                Out.Reward += Discount * (Weights[0] * Body.LastIntake - Weights[1] * Move
                    - Weights[2] * Damage / 100. - Weights[3] * double(Dead));
                Out.Food += Body.LastIntake;
                Out.Move += Move;
                Out.Damage += Damage;
                Out.Death += double(Dead);
                Discount *= Gamma;
                Prepared = false;
                ++Tick;
                ++Out.Steps;
                if (Dead || (Tick >= 20 && Now() - LastCue >= 4. && !Reacting))
                {
                    Finished = true;
                    break;
                }
            }
            Out.Hp = HP;
            Out.X = Body.Pos.X;
            Out.Y = Body.Pos.Y;
            Out.Energy = Body.Energy;
            Out.Request = Decision.Request;
            Out.Executed = Rep.Behavior;
            Out.HeardWalk = Heard & 1;
            Out.HeardRun = (Heard & 2) != 0;
            if (Tick >= MaximumSteps && !Finished)
            {
                Finished = true;
                float Buffer[P::kMaxObsDim];
                std::copy_n(W::Detail::NetInputOf(Perception, 24, Buffer), 24, Out.Parent);
                Out.Hearing[3] = float(Risk);
                return 2;
            }
            return Pending ? 1 : (HP <= 0. || Body.DeathCause != W::kDeathNone ? -1 : 0);
        }
    };
}

#if defined(_WIN32)
#define ECO_EXPORT extern "C" __declspec(dllexport)
#else
#define ECO_EXPORT extern "C" __attribute__((visibility("default")))
#endif

ECO_EXPORT FEncounter* CreateEncounter(const float* Weights) { return new FEncounter(Weights); }
ECO_EXPORT void DeleteEncounter(FEncounter* Env) { delete Env; }
ECO_EXPORT void ResetEncounter(FEncounter* Env, const FScenario* Scenario, double Risk) { Env->Reset(*Scenario, Risk); }
ECO_EXPORT int AdvanceEncounter(FEncounter* Env, int Action, const double* Reward, double Gamma, int Hook, FResult* Out)
{
    return Env->Advance(Action, Reward, Gamma, Hook != 0, *Out);
}

ECO_EXPORT int GoldenHead(const H::FActor* Actor, const float* Parent, const float* Obs, const float* Hearing,
    float* Hidden, float* Logits)
{
    const P::FPolicyNetV3 Net{24, Parent, Parent + 1536, Parent + 1600, Parent + 5696, Parent + 5760, Parent + 6080};
    P::ComputeHidden(Net, Obs, Hidden);
    return Actor->Decide(Hidden, Hearing, Logits);
}
