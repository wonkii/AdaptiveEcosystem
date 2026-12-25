#include "Creature/Runtime/EcoCreatureIntegrationSpawner.h"
#include "Creature/Runtime/EcoEcosystemArchive.h"
#include "Creature/Runtime/EcoCreatureRuntimeTypes.h"
#include "Creature/Runtime/EcoFaunaMotionClock.h"
#include "Creature/Representation/EcoCreatureRepresentationActor.h"
#include "AI/Policy/EcoPolicyV3IntegratedSubsystem.h"
#include "AI/Policy/EcoDeerEncounterLearning.h"
#include "AI/Policy/EcoDeerFootstepHabituation.h"
#include "AI/Policy/EcoPolicyV3IntegratedFragments.h"
#include "AI/Policy/EcoPolicyV3Fragments.h"
#include "AI/Social/Herd/EcoHerdSubsystem.h"
#include "AI/Social/Shelter/EcoShelterSubsystem.h"
#include "AI/Social/EcoSocialFragments.h"
#include "Ecology/EcologySimulationSubsystem.h"
#include "Mass/EcoHerdMigration.h"
#include "Mass/EcoMassFragments.h"
#include "Mass/EcoMassPresentationFragments.h"
#include "Mass/EcoMassTags.h"
#include "Mass/EntityFragments.h"
#include "MassSpawnerSubsystem.h"
#include "MassMovementFragments.h"
#include "MassEntityManager.h"
#include "World/EcoWorldClockSubsystem.h"
#include "World/EcologyWorldSubsystem.h"
#include "World/EcologyRegion.h"
#include "Network/EcoGameState.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Modules/ModuleManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/IConsoleManager.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "UObject/StrongObjectPtr.h"

namespace EcoCheckpoint
{
    constexpr uint32 CheckpointVersion = 16;
    constexpr uint32 ExperienceCheckpointVersion = 24;
    constexpr uint32 FaunaRecoveryCheckpointVersion = 25;
    constexpr int32 CheckpointHeaderBytes = 4 * sizeof(uint32);
    constexpr int32 MaxCheckpointPayloadBytes = 16 * 1024 * 1024;
    // Reserved serialized bit, independent of the level's adaptive routines mask.
    constexpr uint16 HeritableFlightBit = 1 << 15;
    constexpr uint16 HeritableMaintenanceBit = 1 << 14;
    constexpr uint16 NurseryApproachBit = 1 << 13;
    constexpr uint16 PredatorContinuityBit = 1 << 12;
    constexpr uint16 CoveredRefugeForageBit = 1 << 11;
    constexpr uint16 CoveredRefugeMealRotationBit = 1 << 10;
    constexpr uint16 AquaticPatchMealRotationBit = 1 << 9;
    static_assert((uint16(EEcoAdaptiveRoutine::All) & (HeritableFlightBit | HeritableMaintenanceBit | NurseryApproachBit
        | PredatorContinuityBit | CoveredRefugeForageBit | CoveredRefugeMealRotationBit | AquaticPatchMealRotationBit)) == 0);

    uint16 FaunaRulesMask(const AEcoCreatureIntegrationSpawner& Spawner)
    {
        return Spawner.GetAdaptiveRoutineMask()
            | (Spawner.UsesHeritableFlightSpeed() ? HeritableFlightBit : 0)
            | (Spawner.UsesHeritableFaunaMaintenance() ? HeritableMaintenanceBit : 0)
            | (Spawner.UsesAquaticNurseryApproach() ? NurseryApproachBit : 0)
            | (Spawner.UsesPredatorContinuity() ? PredatorContinuityBit : 0)
            | (Spawner.UsesCoveredRefugeForage() ? CoveredRefugeForageBit : 0)
            | (Spawner.UsesCoveredRefugeMealRotation() ? CoveredRefugeMealRotationBit : 0)
            | (Spawner.UsesAquaticPatchMealRotation() ? AquaticPatchMealRotationBit : 0);
    }
    template<class T,class F> void Array(FArchive& A,TArray<T>& Values,int32 Limit,F Item)
    {
        int32 N=Values.Num();A<<N;if(A.IsError()||N<0||N>Limit){A.SetError();return;}
        if(A.IsLoading())Values.SetNum(N);
        for(auto& V:Values){if(A.IsError())break;Item(V);}
    }
    template<class K,class V,class F> void Map(FArchive& A,TMap<K,V>& Values,int32 Limit,F Item)
    {
        int32 N=Values.Num();A<<N;if(A.IsError()||N<0||N>Limit){A.SetError();return;}
        if(A.IsLoading()){
            Values.Reset();for(int32 I=0;I<N&&!A.IsError();++I){K Key;V Value{};A<<Key;Item(Value);
                if(Values.Contains(Key)){A.SetError();break;}Values.Add(Key,MoveTemp(Value));}
        }else for(auto& Pair:Values){K Key=Pair.Key;A<<Key;Item(Pair.Value);}
    }
    struct FAgent
    {
        int64 Id=0,Herd=0;FName Species,Region;FTransform Transform;
        FEcoVitalsFragment Vitals;FEcoVitalsRuntimeFragment Runtime;FEcoLifetimeFragment Lifetime;FEcoDeathFragment Death;
        FEcoCreatureLifecycleFragment Lifecycle;FEcoIntegratedV3Fragment Link;
        FEcoTravelFragment Travel;FEcoHerdTravelFragment Journey;
        bool bFauna=false;
        FEcoFaunaFragment Fauna;
        FVector Velocity=FVector::ZeroVector;
        EcoWorldV3::FHerbBody Body;EcoWorldV3::FHerbPerception Perception;EcoWorldV3::FHerbDecision Decision;
        EcoRepertoireV3::FRepState Rep;EcoRepertoireV3::FControlOutput Control;EcoWorldV3::FThreatAgent Wolf;
    };
    struct FRegion {
        FName Id;FVector Origin;double StartFood=0;int64 Sequence=0;EcoWorldV3::FWorldState Sim;EcoTracesV3::FField Traces;
        EcoLifeV3::FRegionalDanger HumanDanger;FRegionEnvironmentState Environment;TArray<double> CoverGround;
        int32 AdoptedDeer=0,AdoptedWolves=0;
        // Rebuilt from this world's physical shelters. Never serialized runtime handles.
        TArray<int32> ReboundShelters;TArray<int64> ReboundRegistrations;
    };
    struct FHerd { int64 Id=0;FName Species;FVector Center; };
    inline void Travel(FArchive& A,FEcoTravelFragment& T)
    {
        A<<T.TargetRegionId<<T.TargetPosition;Pod(A,T.State);Pod(A,T.MoveSpeed);Pod(A,T.Reason);
        Pod(A,T.DepartureTime);Pod(A,T.LastArrivalTime);Pod(A,T.NextDecisionTime);Pod(A,T.FailedTargetUntil);
    }
    inline void Journey(FArchive& A,FEcoHerdTravelFragment& J)
    {
        A<<J.PlanId<<J.PersistentHerdId<<J.Goal<<J.Reason;Pod(A,J.bActive);Pod(A,J.bPause);Pod(A,J.bStranded);
        Pod(A,J.SpeedScale);Pod(A,J.Waypoint);Pod(A,J.LastProgressTime);Pod(A,J.BestDistance);
    }
    inline void Agent(FArchive& A,FAgent& V)
    {
        A<<V.Id<<V.Herd<<V.Species<<V.Region<<V.Transform;
        Properties(A,V.Vitals);Pod(A,V.Runtime);Pod(A,V.Lifetime);Pod(A,V.Death);Pod(A,V.Lifecycle);
        Pod(A,V.Link.Individual);Pod(A,V.Link.bAdopted);Pod(A,V.Link.bDead);Pod(A,V.Link.DeathCause);
        Pod(A,V.Link.GroundZ);Pod(A,V.Link.PrevGroundZ);Pod(A,V.Link.BlockedMoves);Pod(A,V.Link.ReproducedStep);
        Travel(A,V.Travel);Journey(A,V.Journey);
        A<<V.bFauna<<V.Velocity;
        if(V.bFauna)Pod(A,V.Fauna);
        Pod(A,V.Body);Pod(A,V.Perception);Pod(A,V.Decision);Pod(A,V.Rep);Pod(A,V.Control);Pod(A,V.Wolf);
    }
    inline void Plan(FArchive& A,FEcoHerdJourney& P)
    {
        A<<P.Id<<P.HerdId<<P.Origin<<P.Destination<<P.Reason;Pod(A,P.State);
        Array(A,P.Members,512,[&](int64& Id){A<<Id;});Array(A,P.Points,256,[&](FVector& V){A<<V;});
        Pod(A,P.Started);Pod(A,P.Changed);Pod(A,P.CooldownUntil);Pod(A,P.CorridorWidth);
        Pod(A,P.Arrived);Pod(A,P.Dead);Pod(A,P.Failed);Pod(A,P.bReturning);
    }
    inline FString RuntimeHash()
    {
        static const FString Hash=[](){
#if IS_MONOLITHIC
            const FString Image=FPlatformProcess::ExecutablePath();
#else
            const FString Image=FModuleManager::Get().GetModuleFilename(TEXT("AdaptiveEcosystem"));
#endif
            const auto Digest=FMD5Hash::HashFile(*Image);return Digest.IsValid()?LexToString(Digest):FString();
        }();return Hash;
    }
    inline FString Path(const FString& Slot)
    {
        if(Slot.IsEmpty()||Slot.Len()>48)return {};
        for(TCHAR C:Slot)if(!FChar::IsAlnum(C)&&C!='_'&&C!='-')return {};
        return FPaths::Combine(FPaths::ProjectSavedDir(),TEXT("Ecosystem"),Slot+TEXT(".eco"));
    }
}

/** Narrow friend codec at the existing completed GT boundary, not another runtime owner. */
struct FEcoEcosystemCheckpoint
{
    static void Ledger(FArchive& A,UEcologySimulationSubsystem& E)
    {
        using namespace EcoCheckpoint;
        // Session-only deer experience is default-initialized with each restored region.
        Map(A,E.RegionalStates,64,[&](auto& V){Properties(A,V);Properties(A,V.CompletedEnvironment);Pod(A,V.EffectiveRegenerationMultiplier);Pod(A,V.ProjectedFoodConsumers);});
        Array(A,E.RegionIds,64,[&](FName& V){A<<V;});Array(A,E.SpeciesIds,64,[&](FName& V){A<<V;});
        A<<E.NextStableAgentId<<E.NextSpawnRequestId;
        Map(A,E.SpawnSettings,64,[&](auto& V){Properties(A,V);});Map(A,E.SpawnCursors,64,[&](auto& V){Pod(A,V);});
        A<<E.InitialRequests;Pod(A,E.GlobalPopulationLimit);Properties(A,E.PressureSettings);Pod(A,E.PerAgentConsumptionRate);
        A<<E.LastDeathReceiptStep<<E.DeathReceipts<<E.LastMigrationReceiptStep<<E.MigrationReceipts;
        Properties(A,E.DayEvent);Properties(A,E.NightEvent);Pod(A,E.ResourceEpoch);A<<E.ResourceStepId;Pod(A,E.ResourceTime);
        A<<E.LastDayEventCycle<<E.LastNightEventCycle;
        Map(A,E.PendingManualStarvation,64,[&](double& V){A<<V;});Map(A,E.PendingManualFoodSupply,64,[&](auto& V){Pod(A,V);});
        Array(A,E.CompletedResources,64,[&](auto& V){
            A<<V.WorldEpoch<<V.StepId<<V.Time<<V.RegionId<<V.RegionIndex<<V.Food<<V.Capacity<<V.bDepleted;
            A<<V.EventLoss<<V.SuppliedFood<<V.Consumed<<V.RoundingAdjustment;
        });Map(A,E.LastAcceptedFeedTime,512,[&](double& V){A<<V;});
        Map(A,E.SpatialFood,64,[&](auto& V){Pod(A,V);});
    }
    static bool Run(AEcoCreatureIntegrationSpawner& S,const FString& Slot,bool Loading)
    {
        using namespace EcoCheckpoint;
        auto Reject=[&](const TCHAR* Reason){UE_LOG(LogTemp,Warning,TEXT("[EcoCheckpoint] %s rejected: %s"),Loading?TEXT("Load"):TEXT("Save"),Reason);return false;};
        const FString File=Path(Slot);
        if(File.IsEmpty()||!IsInGameThread()||S.GetNetMode()==NM_Client||!S.bReady||!S.bEnableEcosystemLife||S.bEnableWaves)return Reject(TEXT("authority, ready life-v1 world and valid local slot required; waves unsupported"));
        auto* W=S.GetWorld();auto* M=W->GetSubsystem<UMassSpawnerSubsystem>();auto* E=W->GetSubsystem<UEcologySimulationSubsystem>();
        auto* N=W->GetSubsystem<UEcoPolicyV3IntegratedSubsystem>();auto* Clock=W->GetSubsystem<UEcoWorldClockSubsystem>();
        if(N && N->GetDeerDecisionTree())return Reject(TEXT("V3 deer StateTree checkpoint support is pending"));
        auto* Herds=W->GetSubsystem<UEcoHerdSubsystem>();auto* Journeys=W->GetSubsystem<UEcoHerdMigrationSubsystem>();
        if(!M||!E||!N||!N->IsActive()||!Clock||!Herds||!Journeys||M->GetEntityManagerChecked().IsProcessing()
            ||E->bResourceStepOpen||!E->PendingSpawns.IsEmpty()||!S.BuildAgentLookup())return Reject(TEXT("not a completed authority boundary"));
        auto& EM=M->GetEntityManagerChecked();const int32 NewEpoch=Clock->Current.WorldEpoch;
        for(int32 I=0;I<N->NumContexts();++I)
            if(N->GetContext(I)->FoodPatchCache.Layout.IsValid())
                return Reject(TEXT("S1 patch anchors are experimental; patch checkpoint schema is pending S5"));
        TStrongObjectPtr<UEcologySimulationSubsystem> Staged(NewObject<UEcologySimulationSubsystem>(W));
        TArray<FAgent> Agents;TArray<FRegion> Regions;TArray<FHerd> SavedHerds;
        TMap<int64, FEcoFaunaExperience> Experiences;
        int32 ExperienceMode = S.FaunaExperienceMode;
        int32 FoodVisitMode = S.FaunaFoodVisitMode;
        int32 InteractionMode = S.FaunaInteractionMode;
        const uint32 ExpectedVersion = ExperienceMode > 0 || FoodVisitMode > 0 || InteractionMode > 0
            ? ExperienceCheckpointVersion : CheckpointVersion;
        uint32 Version = !Loading && !S.LastFaunaRecovery.IsEmpty() ? FaunaRecoveryCheckpointVersion : ExpectedVersion;
        TMap<FName,FRegionEnvironmentState> RulesOnlyEnvironment;
        TMap<int64,FEcoHerdJourney> Plans;TMap<int64,double> Shortage,Attempts;
        TMap<FName,FEcoKnownHabitat> HabitatReports;
        TMap<FName,FEcoRegionalMigrationState> RegionalStates;
        TMap<FName,double> HerbRecovery,WolfRecovery;
        TMap<FName, TMap<FName, double>> FaunaRecovery;
        TArray<AEcoCreatureIntegrationSpawner::FPendingBirth> Births;
        TArray<AEcoCreatureIntegrationSpawner::FFaunaBirth> FaunaBirths;
        TMap<int64, FEcoFaunaCarcass> FaunaCarcasses;
        TMap<FName, EcoTracesV3::FField> FaunaScent;
        double FaunaBirthScan=0.;
        int32 HabitatStage=S.FaunaHabitatStage;
        uint16 AdaptiveRoutineMask=EcoCheckpoint::FaunaRulesMask(S);
        bool FaunaPursuitFix=S.UsesFaunaPursuitFix();
        bool FaunaCarrionAccess=S.UsesFaunaCarrionAccess();
        bool FaunaAttackAdvance=S.UsesFaunaAttackAdvance();
        bool FaunaFollowWounded=S.UsesFaunaFollowWounded();
        bool FaunaPersistence=S.UsesFaunaPersistence();
        float ActivityWindow=S.FaunaPersistence.ActivityMemorySeconds, ForageWindow=S.FaunaPersistence.ForageMemorySeconds;
        float RareWeight=S.FaunaPersistence.ScarcePreyValue, EncounterHalf=S.FaunaPersistence.PreyHalfSaturation;
        double PatchUpdate=0.;
        TArray<float> PatchStock;
        TMap<FName,double> PatchSoilMoisture;
        TArray<FName> PatchWaterHabitatIds;
        TArray<FName> PatchIds;
        TArray<TArray<FVector>> PatchAccessPoints;
        TArray<FVector> WetPatchGeometry;
        for (const auto& Patch : S.FaunaHabitatPatches)
        {
            PatchIds.Add(Patch.Id);
            // Forage and shelter access are mutually exclusive on a patch.
            PatchAccessPoints.Add(Patch.ShelterApproachPoints.IsEmpty() ? Patch.ForageAccessPoints : Patch.ShelterApproachPoints);
            PatchWaterHabitatIds.Add(Patch.ForageWaterHabitatId);
            if (Patch.bSubmerged)
            {
                WetPatchGeometry.Add(Patch.Center);
                if (Patch.bHasShoreEntry)
                    WetPatchGeometry.Append({Patch.ShorePoint, Patch.WaterEntryPoint, Patch.DryBankPoint});
            }
        }
        const TArray<FName> ExpectedPatchIds=PatchIds;
        const auto ExpectedPatchAccessPoints = PatchAccessPoints;
        const auto ExpectedPatchWaterHabitatIds = PatchWaterHabitatIds;
        const auto ExpectedWetPatchGeometry = WetPatchGeometry;
        TMap<FName,TMap<FName,AEcoCreatureIntegrationSpawner::FSpeciesTotals>> Totals;
        int64 NextPlan=1,NextHerd=1,Step=0,Successful=0,Deaths=0,GlobalT=0;
        uint64 StrikeSerial=0;
        double ResourceTime=0,MigrationTime=0,BirthScan=0;
        FEcoServerTimeSnapshot Time,Completed;EcoPolicy::FStepClock NativeClock;int32 Phase=0;
        FString MapName=W->GetOutermost()->GetName();MapName=UWorld::RemovePIEPrefix(MapName);
        FString RuntimeIdentity=RuntimeHash();
        if(RuntimeIdentity.IsEmpty())return Reject(TEXT("runtime image hash unavailable"));
        // The serialized routine mask is full. Include the opt-in rule in the existing runtime identity.
        if(S.UsesLandPlantMealRotation())RuntimeIdentity+=TEXT("+LandPlantMealRotation");
        if(S.UsesFaunaBreedingOpportunity())RuntimeIdentity+=TEXT("+FaunaBreedingOpportunity");
        if(S.UsesNativeWolfProvisioning())RuntimeIdentity+=TEXT("+NativeWolfProvisioning");
        if(S.UsesNativeWolfBirthAfterSeparation())RuntimeIdentity+=TEXT("+NativeWolfBirthAfterSeparation");
        if (S.bEnableRuleFaunaPlayerAmbush) RuntimeIdentity += TEXT("+RuleFaunaPlayerAmbush");
        if (S.UsesFunctionalTraits()) RuntimeIdentity += TEXT("+FunctionalTraits");
        if (S.GetCoatPalette()) RuntimeIdentity += S.UsesCoatSelection() ? TEXT("+CoatSelection") : TEXT("+CoatNeutral");
        FString SavedMap=MapName,Build=RuntimeIdentity,Brain=N->GetActiveBrain().Id;
        if(!Loading){
            const double MotionThrough = EcoFaunaMotionClock::CompletedTimeAt(Clock->GetServerTime().ServerTimeSeconds);
            if (!S.FaunaSpecies.IsEmpty() && MotionThrough - FMath::Max(0., S.FaunaMotionTime) > UE_SMALL_NUMBER)
                return Reject(TEXT("pending fauna motion; retry after the simulation catches up"));
            for(int32 I=0;I<N->NumContexts();++I){const auto& C=*N->GetContext(I);
                if(!C.bSpatialFoodRegistered||C.Sim.Rng.External||!ValidGrid(C.Sim.Food))return Reject(TEXT("unsupported native context"));
                auto& R=Regions.AddDefaulted_GetRef();R.Id=C.RegionId;R.Origin=C.OriginCm;R.StartFood=C.StartFood;R.Sequence=C.ResourceReceiptSequence;R.Sim=C.Sim;R.Traces=C.MovementTraces;
                R.HumanDanger=C.KnownHumanDanger;
                R.CoverGround=C.CoverGroundZ;
                R.AdoptedDeer=C.AdoptedDeer;R.AdoptedWolves=C.AdoptedWolves;
                const auto* Actor=W->GetSubsystem<UEcologyWorldSubsystem>()->GetRegion(C.RegionId);
                if(!Actor)return Reject(TEXT("missing environment provider"));R.Environment=Actor->GetEnvironmentState();
            }
            for(const auto& Group:S.Groups){
                if(!Group.bRulesOnly)continue;
                const auto* Actor=W->GetSubsystem<UEcologyWorldSubsystem>()->GetRegion(Group.RegionId);
                if(!Actor)return Reject(TEXT("missing rules-only environment provider"));
                RulesOnlyEnvironment.Add(Group.RegionId,Actor->GetEnvironmentState());
            }
            for(const auto Entity:S.Owned){
                const auto* Link=EM.GetFragmentDataPtr<FEcoIntegratedV3Fragment>(Entity);
                const auto* Fauna=EM.GetFragmentDataPtr<FEcoFaunaFragment>(Entity);
                if(!Fauna&&(!Link||!Link->bAdopted||!Link->Individual.bInitialized))return Reject(TEXT("all native agents must be adopted life-v1"));
                if(EM.GetFragmentDataChecked<FEcoVitalsFragment>(Entity).HP<=0&&!EM.GetFragmentDataChecked<FEcoDeathFragment>(Entity).bCommitted)
                    return Reject(TEXT("pending native death outcome; retry after the resource boundary"));
                const auto& Id=EM.GetFragmentDataChecked<FEcoIdentityFragment>(Entity);auto& A=Agents.AddDefaulted_GetRef();
                A.Id=Id.StableAgentId;A.Species=Id.SpeciesId;A.Region=EM.GetFragmentDataChecked<FEcoRegionFragment>(Entity).CurrentRegionId;
                if (ExpectedVersion == ExperienceCheckpointVersion)
                    if (const auto* Experience = S.FindFaunaExperience(A.Id); Experience && Experience->HasData())
                        Experiences.Add(A.Id, *Experience);
                A.Transform=EM.GetFragmentDataChecked<FTransformFragment>(Entity).GetTransform();A.Vitals=EM.GetFragmentDataChecked<FEcoVitalsFragment>(Entity);
                A.Runtime=EM.GetFragmentDataChecked<FEcoVitalsRuntimeFragment>(Entity);A.Lifetime=EM.GetFragmentDataChecked<FEcoLifetimeFragment>(Entity);
                A.Death=EM.GetFragmentDataChecked<FEcoDeathFragment>(Entity);A.Lifecycle=EM.GetFragmentDataChecked<FEcoCreatureLifecycleFragment>(Entity);
                if(Link)A.Link=*Link;
                if(const auto* Motion=EM.GetFragmentDataPtr<FMassVelocityFragment>(Entity))A.Velocity=Motion->Value;
                A.Travel=EM.GetFragmentDataChecked<FEcoTravelFragment>(Entity);
                if(Fauna){A.bFauna=true;A.Fauna=*Fauna;continue;}
                if(const auto* Member=EM.GetFragmentDataPtr<FEcoHerdMemberFragment>(Entity)){FEcoHerdRuntimeData Data;if(Herds->GetHerdData(Member->HerdRuntimeIndex,Data))A.Herd=Data.PersistentHerdId;}
                if(const auto* J=EM.GetFragmentDataPtr<FEcoHerdTravelFragment>(Entity))A.Journey=*J;
                if(const auto* B=EM.GetFragmentDataPtr<FEcoHerbivoreBodyV3Fragment>(Entity)){
                    A.Body=B->Body;A.Perception=EM.GetFragmentDataChecked<FEcoPerceptionCacheFragment>(Entity).Perception;
                    const auto& Behavior=EM.GetFragmentDataChecked<FEcoBehaviorStateFragment>(Entity);A.Rep=Behavior.Rep;A.Decision=Behavior.Decision;
                    A.Control=EM.GetFragmentDataChecked<FEcoControlOutFragment>(Entity).Control;
                }else A.Wolf=EM.GetFragmentDataChecked<FEcoThreatStateFragment>(Entity).Agent;
            }
            Agents.Sort([](const FAgent& A,const FAgent& B){return A.Id<B.Id;});
            for(const auto& H:Herds->ActiveHerds)if(H.PersistentHerdId>0&&Herds->HerdSpeciesIndices.IsValidIndex(H.RuntimeIndex)
                &&E->SpeciesIds.IsValidIndex(Herds->HerdSpeciesIndices[H.RuntimeIndex]))SavedHerds.Add({H.PersistentHerdId,E->SpeciesIds[Herds->HerdSpeciesIndices[H.RuntimeIndex]],H.Center});
            Plans=Journeys->Plans;Shortage=Journeys->ShortageSince;Attempts=Journeys->NextPlanAttempt;NextPlan=Journeys->NextPlan;NextHerd=Herds->NextPersistentHerdId;
            HabitatReports=Journeys->KnownHabitats;RegionalStates=Journeys->RegionalStates;
            Births=S.PendingBirths;BirthScan=S.NextBirthScan;Totals=S.SpeciesTotals;
            FaunaBirths=S.FaunaBirths;FaunaBirthScan=S.NextFaunaBirthScan;
            FaunaCarcasses=S.FaunaCarcasses;FaunaScent=S.FaunaScent;
            PatchStock=S.FaunaPatchStock;PatchUpdate=S.LastFaunaPatchUpdate;
            PatchSoilMoisture=S.FaunaLocalSoilMoisture;
            HerbRecovery=S.LastHerbRecovery;WolfRecovery=S.LastWolfRecovery;
            FaunaRecovery = S.LastFaunaRecovery;
            Step=S.Step;Successful=S.SuccessfulBirths;Deaths=S.CommittedDeaths;ResourceTime=S.LastResourceTime;MigrationTime=S.NextMigrationTime;
            StrikeSerial=S.StrikeSequence;
            Time=Clock->Current;Completed=S.CompletedTime;GlobalT=N->GlobalT;NativeClock=N->Clock;Phase=N->ClockPhase;
        }
        auto Serialize=[&](FArchive& A){
            if (Version == FaunaRecoveryCheckpointVersion)
            {
                uint32 BaseVersion = ExpectedVersion;
                A << BaseVersion;
                if (BaseVersion != ExpectedVersion) { A.SetError(); return; }
            }
            A<<SavedMap<<Build<<Brain;
            if(Loading&&(SavedMap!=MapName||Build!=RuntimeIdentity||Brain!=N->GetActiveBrain().Id)){A.SetError();return;}
            Properties(A,Time);Properties(A,Completed);A<<Step<<Successful<<Deaths<<GlobalT;
            A<<StrikeSerial;
            A<<ResourceTime<<MigrationTime<<BirthScan;Pod(A,NativeClock);A<<Phase;
            Array(A,Regions,64,[&](FRegion& R){A<<R.Id<<R.Origin<<R.StartFood<<R.Sequence;World(A,R.Sim);
                Pod(A,R.Traces.Events);Pod(A,R.Traces.Serial);Pod(A,R.Traces.Cursor);Pod(A,R.HumanDanger);Properties(A,R.Environment);
                Array(A,R.CoverGround,1024,[&](double& Z){A<<Z;});A<<R.AdoptedDeer<<R.AdoptedWolves;});
            Map(A,RulesOnlyEnvironment,64,[&](FRegionEnvironmentState& State){Properties(A,State);});
            Array(A,Agents,1024,[&](FAgent& V){Agent(A,V);});
            Array(A,SavedHerds,512,[&](FHerd& H){A<<H.Id<<H.Species<<H.Center;});
            Map(A,Plans,512,[&](FEcoHerdJourney& P){Plan(A,P);});Map(A,Shortage,512,[&](double& V){A<<V;});Map(A,Attempts,512,[&](double& V){A<<V;});
            Map(A,HabitatReports,64,[&](auto& V){Pod(A,V);});
            Map(A,RegionalStates,64,[&](auto& R){
                Array(A,R.Residents,1024,[&](int64& Id){A<<Id;});Array(A,R.Approved,1024,[&](int64& Id){A<<Id;});
                A<<R.ShortageSince<<R.RecoverySince<<R.NextDeparture<<R.Initial<<R.KeepFloor<<R.Supported<<R.Projected<<R.bEpisode<<R.Reason;
            });
            Map(A,HerbRecovery,64,[&](double& V){A<<V;});Map(A,WolfRecovery,64,[&](double& V){A<<V;});
            if (Version == FaunaRecoveryCheckpointVersion)
                Map(A, FaunaRecovery, 64, [&](auto& History) { Map(A, History, 64, [&](double& Value) { A << Value; }); });
            A<<NextPlan<<NextHerd;
            Array(A,Births,128,[&](auto& P){A<<P.ParentA<<P.ParentB<<P.Region<<P.Due<<P.bPredator;});
            A<<FaunaBirthScan;
            Array(A,FaunaBirths,128,[&](auto& P){A<<P.Region<<P.Species<<P.ParentA<<P.ParentB<<P.Due<<P.NestId<<P.NurseryId;});
            Map(A,FaunaCarcasses,1024,[&](auto& C){
                A<<C.Position<<C.Region<<C.Species<<C.OpenAt<<C.ExpiresAt<<C.ExclusiveUntil<<C.KillerId
                    <<C.PlacesResetAt<<C.UsedPlaces<<C.FeedingPlaces<<C.bGrounded<<C.bWaterborne<<C.bFloats<<C.Remaining;
                if (ExpectedVersion == ExperienceCheckpointVersion) A<<C.ProducerSpecies;});
            Map(A,FaunaScent,64,[&](auto& F){Pod(A,F.Events);Pod(A,F.Serial);Pod(A,F.Cursor);});
            A<<HabitatStage<<PatchUpdate<<AdaptiveRoutineMask<<FaunaPursuitFix<<FaunaCarrionAccess<<FaunaAttackAdvance<<FaunaFollowWounded;
            A<<FaunaPersistence<<ActivityWindow<<ForageWindow<<RareWeight<<EncounterHalf;
            Array(A,PatchIds,64,[&](FName& Id){A<<Id;});
            Array(A,PatchAccessPoints,64,[&](TArray<FVector>& Points){
                Array(A,Points,8,[&](FVector& Point){A<<Point;});
            });
            Array(A,PatchStock,64,[&](float& Stock){A<<Stock;});
            Array(A,PatchWaterHabitatIds,64,[&](FName& Id){A<<Id;});
            Array(A,WetPatchGeometry,64*4,[&](FVector& Point){A<<Point;});
            Map(A,PatchSoilMoisture,64,[&](double& Moisture){A<<Moisture;});
            Map(A,Totals,64,[&](auto& T){Map(A,T,64,[&](auto& V){Pod(A,V);});});
            Ledger(A,Loading?*Staged:*E);
            if (ExpectedVersion == ExperienceCheckpointVersion)
            {
                A << ExperienceMode << FoodVisitMode << InteractionMode;
                Map(A, Experiences, 1024, [&](FEcoFaunaExperience& Memory)
                {
                    auto& LongTerm = Memory.LongTerm;
                    A << LongTerm.ConditionAt << LongTerm.Condition << LongTerm.ExplorationAt << LongTerm.Exploration
                        << LongTerm.AssociationAt << LongTerm.Association << LongTerm.LastSocialAt;
                    Array(A, LongTerm.Partners, FEcoFaunaLongTermExperience::MaxPartners, [&](auto& Partner) {
                        A << Partner.AgentId << Partner.At << Partner.Familiarity;
                    });
                    Array(A, Memory.Sites, FEcoFaunaExperience::MaxSites, [&](FEcoExperienceEstimate& Estimate)
                    {
                        uint8 Activity = uint8(Estimate.Key.Activity);
                        uint8 Outcome = uint8(Estimate.LastOutcome);
                        A << Activity << Estimate.Key.Region << Estimate.Key.Site << Estimate.Key.Cell
                            << Estimate.UpdatedAt << Outcome << Estimate.AccessAt << Estimate.Success << Estimate.Failure
                            << Estimate.DangerAt << Estimate.Danger << Estimate.AvailabilityAt << Estimate.Unavailable;
                        if (A.IsLoading())
                        {
                            Estimate.Key.Activity = EEcoExperienceActivity(Activity);
                            Estimate.LastOutcome = EEcoExperienceOutcome(Outcome);
                        }
                    });
                    Array(A, Memory.Encounters, FEcoFaunaExperience::MaxEncounters + FEcoFaunaExperience::MaxInteractionEncounters,
                        [&](FEcoEncounterEstimate& Estimate)
                    {
                        uint8 Kind = uint8(Estimate.Key.Kind), Medium = uint8(Estimate.Key.Medium);
                        A << Kind << Medium << Estimate.Key.Region << Estimate.Key.OtherSpecies << Estimate.Key.Site
                            << Estimate.Key.Cell << Estimate.At << Estimate.Success << Estimate.Setback;
                        if (A.IsLoading())
                        {
                            Estimate.Key.Kind = EEcoEncounterKind(Kind);
                            Estimate.Key.Medium = EEcoEncounterMedium(Medium);
                        }
                    });
                    Array(A, Memory.FoodVisits, FEcoFaunaExperience::MaxFoodVisits, [&](FEcoFoodVisitEstimate& Estimate)
                    {
                        uint8 Kind = uint8(Estimate.Key.Kind), Medium = uint8(Estimate.Key.Medium);
                        A << Kind << Medium << Estimate.Key.Region << Estimate.Key.Site << Estimate.Key.Cell << Estimate.Key.bNight
                            << Estimate.EndedAt << Estimate.Evidence << Estimate.Shortfall << Estimate.LastDuration;
                        if (A.IsLoading())
                        {
                            Estimate.Key.Kind = EEcoEncounterKind(Kind);
                            Estimate.Key.Medium = EEcoEncounterMedium(Medium);
                        }
                    });
                });
            }
        };
        TArray<uint8> Bytes;
        if(!Loading){
            FMemoryWriter Memory(Bytes);FObjectAndNameAsStringProxyArchive A(Memory,false);Serialize(A);
            if(A.IsError()||Bytes.Num()>MaxCheckpointPayloadBytes)return Reject(TEXT("serialization budget"));
            const uint32 Crc=FCrc::MemCrc32(Bytes.GetData(),Bytes.Num());uint32 Magic=0x45434f31,Length=Bytes.Num();
            TArray<uint8> Output;FMemoryWriter Header(Output);Header<<Magic<<Version<<Length;uint32 Check=Crc;Header<<Check;Header.Serialize(Bytes.GetData(),Bytes.Num());
            IFileManager::Get().MakeDirectory(*FPaths::GetPath(File),true);
            if(!FFileHelper::SaveArrayToFile(Output,*(File+TEXT(".tmp")))||!IFileManager::Get().Move(*File,*(File+TEXT(".tmp")),true,true))return Reject(TEXT("atomic checkpoint write"));
            UE_LOG(LogTemp,Log,TEXT("[EcoCheckpoint] Saved Slot=%s Agents=%d Step=%lld Native=%lld Bytes=%d"),*Slot,Agents.Num(),Step,GlobalT,Output.Num());
            for(const auto& R:Regions)
                UE_LOG(LogTemp,Log,TEXT("[EcoCheckpoint] SavedRegion=%s Food=%.9f"),*R.Id.ToString(),R.Sim.Food.Total());
            return true;
        }
        const int64 FileSize=IFileManager::Get().FileSize(*File);
        if(FileSize<CheckpointHeaderBytes||FileSize>CheckpointHeaderBytes+MaxCheckpointPayloadBytes
            ||!FFileHelper::LoadFileToArray(Bytes,*File)||Bytes.Num()!=FileSize)return Reject(TEXT("missing/oversized checkpoint"));
        FMemoryReader Memory(Bytes);uint32 Magic=0,Length=0,Crc=0;Memory<<Magic<<Version<<Length<<Crc;
        if(Magic!=0x45434f31||(Version!=ExpectedVersion&&Version!=FaunaRecoveryCheckpointVersion)||Length!=uint32(Bytes.Num()-CheckpointHeaderBytes)
            ||FCrc::MemCrc32(Bytes.GetData()+CheckpointHeaderBytes,Length)!=Crc)return Reject(TEXT("version/length/checksum mismatch"));
        FObjectAndNameAsStringProxyArchive A(Memory,false);A.ArMaxSerializeSize=MaxCheckpointPayloadBytes;Serialize(A);
        if(SavedMap!=MapName)return Reject(TEXT("map identity mismatch"));
        if(Build!=RuntimeIdentity)return Reject(TEXT("runtime image or fauna rule mismatch"));
        if(Brain!=N->GetActiveBrain().Id)return Reject(TEXT("active brain mismatch"));
        if(A.IsError()||Memory.Tell()!=Bytes.Num())return Reject(TEXT("invalid checkpoint archive payload"));
        if (ExperienceMode != S.FaunaExperienceMode) return Reject(TEXT("fauna experience mode mismatch"));
        if (FoodVisitMode != S.FaunaFoodVisitMode) return Reject(TEXT("fauna food visit mode mismatch"));
        if (InteractionMode != S.FaunaInteractionMode) return Reject(TEXT("fauna interaction mode mismatch"));
        if(Regions.Num()!=N->NumContexts()||Agents.Num()>2*S.GlobalPopulationLimit
            ||!FMath::IsFinite(Time.ServerTimeSeconds)||Time.ServerTimeSeconds<0||Step<0||GlobalT<0
            ||Successful<Deaths||Staged->bResourceStepOpen)return Reject(TEXT("invalid checkpoint clock or population"));
        if(Step<S.Step||GlobalT<N->GlobalT)return Reject(TEXT("live rollback is unsupported; restore this checkpoint during server startup"));
        uint32 ResetRevision=0;for(const auto Entity:S.Owned)
            if(const auto* Reset=EM.GetFragmentDataPtr<FEcoMovementDiscontinuityFragment>(Entity))ResetRevision=FMath::Max(ResetRevision,Reset->Revision);
        if(ResetRevision==MAX_uint32)return Reject(TEXT("presentation reset revision exhausted"));++ResetRevision;
        TSet<FName> RegionNames;for(auto& R:Regions){
            const auto* C=N->FindContext(R.Id);if(!C||RegionNames.Contains(R.Id)||!C->OriginCm.Equals(R.Origin,.01)||C->Sim.Config.WorldSize!=R.Sim.Config.WorldSize
                ||!R.Sim.Config.bEcosystemLife||R.Sim.T!=GlobalT||!ValidGrid(R.Sim.Food)||!Staged->RegionalStates.Contains(R.Id))return Reject(TEXT("region layout mismatch"));
            if(R.AdoptedDeer<0||R.AdoptedWolves<0||R.AdoptedDeer>Successful||R.AdoptedWolves>Successful)return Reject(TEXT("invalid native adoption ordinal"));
            if(C->Sim.Config.bNaturalHabitats!=R.Sim.Config.bNaturalHabitats||C->Sim.Config.bWildRefuges!=R.Sim.Config.bWildRefuges
                ||C->Sim.Food.Vegetation.bHabitatDynamics!=R.Sim.Food.Vegetation.bHabitatDynamics
                ||R.Sim.Config.Vegetation.bHabitatDynamics!=R.Sim.Food.Vegetation.bHabitatDynamics
                ||C->Sim.Config.HabitatSignature!=R.Sim.Config.HabitatSignature||R.Sim.RepCfg.bFootprintArrival==R.Sim.Config.bNaturalHabitats)
                return Reject(TEXT("habitat profile/authoring or arrival contract changed"));
            if(R.Sim.Config.bNaturalHabitats&&(!R.Sim.Config.NaturalGround.IsValid()
                ||C->Sim.Config.NaturalGround.MaxSlopeDegrees!=R.Sim.Config.NaturalGround.MaxSlopeDegrees||C->Sim.Config.NaturalGround.StepUpCm!=R.Sim.Config.NaturalGround.StepUpCm
                ||C->Sim.Config.NaturalGround.DropCm!=R.Sim.Config.NaturalGround.DropCm||C->Sim.Config.NaturalGround.WadingDepthCm!=R.Sim.Config.NaturalGround.WadingDepthCm))return Reject(TEXT("ground traversal profile changed"));
            const auto* Food=Staged->SpatialFood.Find(R.Id);
            if(!std::isfinite(R.HumanDanger.Human)||R.HumanDanger.Human<0||R.HumanDanger.Human>1||!std::isfinite(R.HumanDanger.Updated)
                ||R.HumanDanger.Updated<0||R.HumanDanger.Updated>GlobalT*EcoRepertoireV3::kStepSeconds||!std::isfinite(R.HumanDanger.NextExposure)
                ||R.HumanDanger.NextExposure<R.HumanDanger.Updated)return Reject(TEXT("invalid recognized regional evidence"));
            if(!Food||Food->Sequence!=R.Sequence||!FMath::IsNearlyEqual(Food->Amount,R.Sim.Food.Total(),1e-5))return Reject(TEXT("native/ledger conservation mismatch"));
            // Resume only against the same physical refuge/obstacle geometry. No invisible saved walls.
            if(C->Sim.Config.Obstacles.Discs!=R.Sim.Config.Obstacles.Discs)return Reject(TEXT("physical obstacles changed"));
            TArray<int32> CoverMap;
            if(!MapCoverGeometry(R.Sim.Config.Covers,C->Sim.Config.Covers,CoverMap)||R.CoverGround.Num()!=CoverMap.Num())return Reject(TEXT("physical refuge layout changed or not ready"));
            R.ReboundShelters.Init(INDEX_NONE,CoverMap.Num());R.ReboundRegistrations.Init(0,CoverMap.Num());
            for(int32 K=0;K<CoverMap.Num();++K){const int32 Live=CoverMap[K];
                if(!std::isfinite(R.CoverGround[K]))return Reject(TEXT("invalid refuge height"));
                if(Live==INDEX_NONE)continue;
                if(!C->CoverGroundZ.IsValidIndex(Live)||FMath::Abs(C->CoverGroundZ[Live]-R.CoverGround[K])>1
                    ||!C->CoverShelterIndices.IsValidIndex(Live)||!C->CoverRegistrations.IsValidIndex(Live))return Reject(TEXT("physical refuge height/bindings changed"));
                if(R.Sim.Config.bProtectedRefuges){const auto* Shelters=W->GetSubsystem<UEcoShelterSubsystem>();const int32 Index=C->CoverShelterIndices[Live];
                    if(!Shelters||!Shelters->IsValidShelterIndex(Index)||Shelters->GetShelters()[Index].RegistrationId!=C->CoverRegistrations[Live])return Reject(TEXT("physical refuge registration not ready"));
                }
                R.ReboundShelters[K]=C->CoverShelterIndices[Live];R.ReboundRegistrations[K]=C->CoverRegistrations[Live];
            }
            RegionNames.Add(R.Id);
            for(const auto& T:R.Traces.Events)if(T.Id&&(!std::isfinite(T.X)||!std::isfinite(T.Y)||!std::isfinite(T.Z)||!std::isfinite(T.Time)
                ||std::abs(T.X)>100000||std::abs(T.Y)>100000||T.Time<0||T.Time>GlobalT*EcoRepertoireV3::kStepSeconds+1||T.Id>R.Traces.Serial||T.Source<=0))return Reject(TEXT("invalid movement evidence"));
        }
        int32 RulesOnlyCount=0;
        for(const auto& Group:S.Groups){
            if(!Group.bRulesOnly)continue;
            ++RulesOnlyCount;
            const FName Id=Group.RegionId;
            const auto* State=RulesOnlyEnvironment.Find(Id);
            if(!State||RegionNames.Contains(Id)||!Staged->RegionalStates.Contains(Id)||Staged->SpatialFood.Contains(Id)
                ||!W->GetSubsystem<UEcologyWorldSubsystem>()->GetRegion(Id)
                ||!FMath::IsFinite(State->Temperature)||!FMath::IsFinite(State->Humidity)||State->Humidity<0||State->Humidity>1
                ||!FMath::IsFinite(State->Rainfall)||State->Rainfall<0||State->Rainfall>1
                ||uint8(State->DayPhase)>uint8(EEcoDayPhase::Dawn)||uint8(State->WeatherState)>uint8(EEcoWeatherState::Drought))
                return Reject(TEXT("invalid rules-only region or environment"));
            RegionNames.Add(Id);
        }
        if(RulesOnlyCount!=RulesOnlyEnvironment.Num()||RegionNames.Num()!=Staged->RegionIds.Num())
            return Reject(TEXT("rules-only region layout mismatch"));
        for(const auto* History:{&HerbRecovery,&WolfRecovery})for(const auto& Pair:*History)
            if(!RegionNames.Contains(Pair.Key)||!std::isfinite(Pair.Value)||Pair.Value<0||Pair.Value>Time.ServerTimeSeconds)return Reject(TEXT("invalid recovery operation history"));
        for (const auto& Species : FaunaRecovery)
        {
            if (!S.FindFauna(Species.Key) || Species.Value.IsEmpty()) return Reject(TEXT("invalid fauna recovery species"));
            for (const auto& Region : Species.Value)
                if (!RegionNames.Contains(Region.Key) || !FMath::IsFinite(Region.Value)
                    || Region.Value < 0. || Region.Value > Time.ServerTimeSeconds)
                    return Reject(TEXT("invalid fauna recovery operation history"));
        }
        TSet<int64> Ids;int32 Alive=0;for(const auto& V:Agents){
            const auto* C=N->FindContext(V.Region);const bool Herb=V.Species==TEXT("Herbivore");
            const auto& TravelState = V.Travel;
            if (uint8(TravelState.State) > uint8(EEcoResidenceState::WaitingForFood)
                || uint8(TravelState.Reason) > uint8(EEcoMigrationReason::ReturnHome)
                || TravelState.TargetPosition.ContainsNaN() || !FMath::IsFinite(TravelState.MoveSpeed)
                || !FMath::IsFinite(TravelState.DepartureTime) || !FMath::IsFinite(TravelState.LastArrivalTime)
                || !FMath::IsFinite(TravelState.NextDecisionTime) || !FMath::IsFinite(TravelState.FailedTargetUntil)
                || (TravelState.State == EEcoResidenceState::Traveling
                    && (!RegionNames.Contains(TravelState.TargetRegionId) || TravelState.DepartureTime < 0.
                        || TravelState.DepartureTime > Time.ServerTimeSeconds
                        || (V.bFauna && (TravelState.TargetRegionId == V.Region || TravelState.MoveSpeed <= 0.
                            || TravelState.NextDecisionTime <= TravelState.DepartureTime)))))
                return Reject(TEXT("invalid travel state"));
            if(V.bFauna){
                const auto* Profile=S.FindFauna(V.Species);
                const auto& F=V.Fauna;
                if(!RegionNames.Contains(V.Region)||!Profile||V.Id<=0||Ids.Contains(V.Id)||V.Id>=Staged->NextStableAgentId
                    ||V.Transform.ContainsNaN()||V.Velocity.ContainsNaN()||!FMath::IsFinite(V.Vitals.HP)||!FMath::IsFinite(V.Vitals.Energy)
                    ||!F.Life.bInitialized||!F.Life.Genome.IsValid()||!FMath::IsFinite(F.Life.Born)
                    ||F.Life.MaturitySeconds!=Profile->MaturitySeconds||F.Home.ContainsNaN()||F.Goal.ContainsNaN()
                    ||F.ForageMemoryPosition.ContainsNaN()||!FMath::IsFinite(F.ForageIntake)||F.ForageIntake<0.f
                    ||!FMath::IsFinite(F.LastForageIntakeAt)||F.LastForageIntakeAt< -1.||F.LastForageIntakeAt>Time.ServerTimeSeconds
                    ||!FMath::IsFinite(F.MaintenanceScale)||F.MaintenanceScale<.1f||F.MaintenanceScale>1.f
                    ||!FMath::IsFinite(F.FunctionalEffort)||F.FunctionalEffort<0.f||F.FunctionalEffort>1.f
                    ||F.LandingPoint.ContainsNaN()||F.SwimEntry.ContainsNaN()
                    ||!FMath::IsFinite(F.Stamina)||F.Stamina<0||F.Stamina>1
                    ||uint8(F.Flight)>uint8(EEcoFaunaFlightPhase::Dive)
                    ||(F.Flight==EEcoFaunaFlightPhase::Dive&&!Profile->bCanDiveHunt)
                    ||uint8(F.ShorePhase)>uint8(EEcoFaunaShorePhase::ClearingBank)
                    ||(F.bSwimming&&Profile->Locomotion!=EEcoFaunaLocomotion::Amphibious)
                    ||(F.ShorePhase==EEcoFaunaShorePhase::ClearingBank
                        &&(F.bSwimming||Profile->Locomotion!=EEcoFaunaLocomotion::Amphibious))
                    ||((F.ShorePhase==EEcoFaunaShorePhase::Entering||F.ShorePhase==EEcoFaunaShorePhase::Exiting)
                        &&!F.bSwimming))return Reject(TEXT("invalid fauna identity or state"));
                Ids.Add(V.Id);Alive+=V.Vitals.HP>0;
                continue;
            }
            const bool FiniteBody=Herb?std::isfinite(V.Body.Pos.X)&&std::isfinite(V.Body.Pos.Y)&&std::isfinite(V.Body.Energy)&&std::isfinite(V.Body.Reserve):std::isfinite(V.Wolf.State.PosX)&&std::isfinite(V.Wolf.State.PosY);
            if(!C||V.Id<=0||Ids.Contains(V.Id)||(!Herb&&V.Species!=TEXT("Wolf"))||!V.Link.bAdopted||!V.Link.Individual.bInitialized||!V.Link.Individual.Genome.IsValid()
                ||!FiniteBody||V.Transform.ContainsNaN()||!FMath::IsFinite(V.Vitals.HP)||!FMath::IsFinite(V.Link.GroundZ)||!FMath::IsFinite(V.Link.Individual.Born)
                ||V.Id>=Staged->NextStableAgentId)return Reject(TEXT("invalid individual identity/body/genome"));
            const auto& Life=V.Link.Individual;
            if(!Life.Memory.IsHuntMemoryValid()||Life.Memory.HuntTime>GlobalT*EcoRepertoireV3::kStepSeconds)
                return Reject(TEXT("invalid remembered hunt location"));
            if(!std::isfinite(Life.MaturitySeconds)||Life.MaturitySeconds<180||Life.MaturitySeconds>7200
                ||!std::isfinite(Life.FemaleBirthFraction)||Life.FemaleBirthFraction<.25||Life.FemaleBirthFraction>.75
                ||uint8(Life.Sex)>2||(Life.bNaturalPopulation&&Life.Sex==EcoLifeV3::ESex::Unspecified)
                ||Life.Caregiver<0||Life.Caregiver==V.Id||Life.FamilyObserved<0||Life.FamilyObserved==V.Id||Life.FamilyMode>3||!std::isfinite(Life.NextFamilyScan)
                ||!std::isfinite(Life.FamilySeen)||!std::isfinite(Life.FamilyX)||!std::isfinite(Life.FamilyY)
                ||!std::isfinite(Life.FamilyOriginX)||!std::isfinite(Life.FamilyOriginY))return Reject(TEXT("invalid age/family evidence"));
            if(!std::isfinite(Life.NextForageScan)||Life.NextForageScan<0||!std::isfinite(Life.ForageOriginX)||!std::isfinite(Life.ForageOriginY)
                ||Life.ForageCell< -1||Life.ForageCell>=65536||Life.MotionReason>3)return Reject(TEXT("invalid local forage evidence"));
            const auto& Residence=Life.Residence;
            if(!std::isfinite(Life.SettlementUntil)||Life.SettlementUntil<0||!std::isfinite(Life.SettlementX)||!std::isfinite(Life.SettlementY))return Reject(TEXT("invalid settlement intent"));
            if(Residence.Cover< -1||Residence.Cover>=1024||Residence.RequestedCover< -1||Residence.RequestedCover>=1024||Residence.Phase>5||Residence.Registration<0
                ||!std::isfinite(Residence.X)||!std::isfinite(Residence.Y)||!std::isfinite(Residence.OriginX)||!std::isfinite(Residence.OriginY)
                ||!std::isfinite(Residence.SettledSince)||!std::isfinite(Residence.NextSearch)||!std::isfinite(Residence.LastProgress)||!std::isfinite(Residence.LastDistance))return Reject(TEXT("invalid habitat residence"));
            if(!std::isfinite(Life.Nutrition)||Life.Nutrition<0||Life.Nutrition>1||!std::isfinite(Life.MealRemaining)||Life.MealRemaining<0||Life.MealRemaining>.6
                ||!std::isfinite(Life.MeatIssued)||!std::isfinite(Life.MeatConsumed)||!std::isfinite(Life.MeatWasted)
                ||!FMath::IsNearlyEqual(Life.MeatIssued,Life.MeatConsumed+Life.MeatWasted+Life.MealRemaining,1e-8))return Reject(TEXT("invalid carcass conservation"));
            Ids.Add(V.Id);Alive+=V.Vitals.HP>0;
        }
        // Retained corpses consume snapshot rows, not living population capacity.
        if(Alive>S.GlobalPopulationLimit||Alive!=Successful-Deaths||NextHerd<=0||NextPlan<=0||Staged->RegionIds!=E->RegionIds||Staged->GlobalPopulationLimit!=S.GlobalPopulationLimit)return Reject(TEXT("population/identity allocator mismatch"));
        for (const auto& Pair : Experiences)
        {
            const auto* Owner = Agents.FindByPredicate([&](const FAgent& Agent) { return Agent.Id == Pair.Key; });
            const auto& LongTerm = Pair.Value.LongTerm;
            if (!Owner || !Pair.Value.HasData() || !LongTerm.IsValid(Pair.Key, Time.ServerTimeSeconds)
                || (Owner->Vitals.HP <= 0.f && (!Pair.Value.Sites.IsEmpty() || !LongTerm.Partners.IsEmpty()
                    || !Pair.Value.Encounters.IsEmpty() || !Pair.Value.FoodVisits.IsEmpty() || LongTerm.ExplorationAt >= 0.
                    || LongTerm.AssociationAt >= 0. || LongTerm.LastSocialAt >= 0.)))
                return Reject(TEXT("invalid experience owner"));
            for (int32 Index = 0; Index < Pair.Value.Sites.Num(); ++Index)
            {
                const auto& Estimate = Pair.Value.Sites[Index];
                if (!Estimate.IsValid(Time.ServerTimeSeconds) || !RegionNames.Contains(Estimate.Key.Region))
                    return Reject(TEXT("invalid experience estimate"));
                for (int32 Previous = 0; Previous < Index; ++Previous)
                    if (Pair.Value.Sites[Previous].Key == Estimate.Key) return Reject(TEXT("duplicate experience site"));
            }
            int32 InteractionCount = 0;
            for (int32 Index = 0; Index < Pair.Value.Encounters.Num(); ++Index)
            {
                const auto& Estimate = Pair.Value.Encounters[Index];
                if (!Estimate.IsValid(Time.ServerTimeSeconds) || !RegionNames.Contains(Estimate.Key.Region)
                    || Estimate.Key.OtherSpecies == Owner->Species)
                    return Reject(TEXT("invalid encounter estimate"));
                InteractionCount += FEcoFaunaExperience::IsInteractionEncounter(Estimate.Key.Kind);
                for (int32 Previous = 0; Previous < Index; ++Previous)
                    if (Pair.Value.Encounters[Previous].Key == Estimate.Key) return Reject(TEXT("duplicate encounter context"));
            }
            if (InteractionCount > FEcoFaunaExperience::MaxInteractionEncounters
                || Pair.Value.Encounters.Num() - InteractionCount > FEcoFaunaExperience::MaxEncounters)
                return Reject(TEXT("invalid encounter capacity"));
            for (int32 Index = 0; Index < Pair.Value.FoodVisits.Num(); ++Index)
            {
                const auto& Estimate = Pair.Value.FoodVisits[Index];
                if (!Estimate.IsValid(Time.ServerTimeSeconds) || !RegionNames.Contains(Estimate.Key.Region))
                    return Reject(TEXT("invalid food visit estimate"));
                for (int32 Previous = 0; Previous < Index; ++Previous)
                    if (Pair.Value.FoodVisits[Previous].Key == Estimate.Key) return Reject(TEXT("duplicate food visit site"));
            }
        }
        if(!FMath::IsFinite(FaunaBirthScan))return Reject(TEXT("invalid fauna birth schedule"));
        if(HabitatStage!=S.FaunaHabitatStage||AdaptiveRoutineMask!=EcoCheckpoint::FaunaRulesMask(S)
            ||FaunaPursuitFix!=S.UsesFaunaPursuitFix()||FaunaCarrionAccess!=S.UsesFaunaCarrionAccess()
            ||FaunaAttackAdvance!=S.UsesFaunaAttackAdvance()||FaunaFollowWounded!=S.UsesFaunaFollowWounded()
            ||FaunaPersistence!=S.UsesFaunaPersistence()
            ||(FaunaPersistence&&(ActivityWindow!=S.FaunaPersistence.ActivityMemorySeconds
                ||ForageWindow!=S.FaunaPersistence.ForageMemorySeconds||RareWeight!=S.FaunaPersistence.ScarcePreyValue
                ||EncounterHalf!=S.FaunaPersistence.PreyHalfSaturation))
            ||PatchIds!=ExpectedPatchIds||PatchAccessPoints!=ExpectedPatchAccessPoints||PatchStock.Num()!=PatchIds.Num()
            ||WetPatchGeometry!=ExpectedWetPatchGeometry
            ||PatchWaterHabitatIds!=ExpectedPatchWaterHabitatIds||PatchSoilMoisture.Num()!=S.FaunaLocalSoilMoisture.Num()
            ||!FMath::IsFinite(PatchUpdate)||PatchUpdate<0.||PatchUpdate>Time.ServerTimeSeconds)
            return Reject(TEXT("fauna habitat layout or clock mismatch"));
        for(const auto& Pair:PatchSoilMoisture)
            if(!S.FaunaLocalSoilMoisture.Contains(Pair.Key)||!EcoVegetationV3::IsFraction(Pair.Value))
                return Reject(TEXT("invalid fauna patch soil moisture"));
        for(int32 Index=0;Index<PatchStock.Num();++Index)
        {
            const auto& Patch=S.FaunaHabitatPatches[Index];
            if(!FMath::IsFinite(PatchStock[Index])||PatchStock[Index]<0.f
                ||PatchStock[Index]>(Patch.Stage<=HabitatStage?Patch.Capacity:0.f))
                return Reject(TEXT("invalid fauna patch stock"));
        }
        for(const auto& B:FaunaBirths){
            const auto* Species=S.FindFauna(B.Species);
            if(!Species||!RegionNames.Contains(B.Region)||!Ids.Contains(B.ParentA)||!Ids.Contains(B.ParentB)
                ||B.ParentA==B.ParentB||!FMath::IsFinite(B.Due))return Reject(TEXT("invalid fauna parent reservation"));
            const bool bHasSite=!B.NestId.IsNone()&&S.FaunaPerches.ContainsByPredicate([&](const auto& Site){
                return Site.NestId==B.NestId&&Site.RegionId==B.Region&&Site.SpeciesId==B.Species;
            });
            if(Species->NestlingSeconds>0.f?!bHasSite:!B.NestId.IsNone())return Reject(TEXT("invalid fauna nest reservation"));
            const bool bHasNursery = !B.NurseryId.IsNone() && S.FaunaHabitatPatches.ContainsByPredicate([&](const auto& Patch){
                return Patch.Id==B.NurseryId && Patch.bAquaticNursery && Patch.Stage<=HabitatStage
                    && Patch.RegionId==B.Region && Patch.Consumers.Contains(B.Species);
            });
            if(Species->IsAquatic()?!bHasNursery:!B.NurseryId.IsNone())return Reject(TEXT("invalid fauna nursery reservation"));
        }
        for(const auto& Pair:FaunaCarcasses){
            const auto& C=Pair.Value;
            if(Pair.Key<=0||Pair.Key>=Staged->NextStableAgentId||!RegionNames.Contains(C.Region)||C.Species.IsNone()
                ||C.Position.ContainsNaN()||!FMath::IsFinite(C.OpenAt)||!FMath::IsFinite(C.ExpiresAt)||C.ExpiresAt<C.OpenAt
                ||(C.bGrounded&&C.bWaterborne)
                ||!FMath::IsFinite(C.ExclusiveUntil)||!FMath::IsFinite(C.Remaining)||C.Remaining<0.f
                ||C.FeedingPlaces<=0||C.UsedPlaces<0||C.UsedPlaces>C.FeedingPlaces)return Reject(TEXT("invalid fauna carcass stock"));
        }
        for(auto& Pair:FaunaScent){
            if(!RegionNames.Contains(Pair.Key)||Pair.Value.Cursor!=static_cast<unsigned>(Pair.Value.Serial))
                return Reject(TEXT("invalid fauna scent region or cursor"));
            for(const auto& T:Pair.Value.Events)
                if(T.Id&&(!FMath::IsFinite(T.X)||!FMath::IsFinite(T.Y)||!FMath::IsFinite(T.Z)||!FMath::IsFinite(T.Time)
                    ||FMath::Abs(T.X)>100000||FMath::Abs(T.Y)>100000
                    ||T.Time<0||T.Time>Time.ServerTimeSeconds+1||T.Id>Pair.Value.Serial||T.Source<=0))
                    return Reject(TEXT("invalid fauna scent evidence"));
            Pair.Value.Rebuild();
        }
        TMap<int64, const FEcoHerdJourney*> PlansById;
        for(const auto& Pair:Plans){const auto& P=Pair.Value;
            if(Pair.Key!=P.Id||P.Id<=0||P.Id>=NextPlan||P.Points.Num()<2||!RegionNames.Contains(P.Origin)||!RegionNames.Contains(P.Destination))return Reject(TEXT("invalid journey"));
            if (PlansById.Contains(P.Id) || uint8(P.State) > uint8(EEcoHerdJourneyState::Abandoned)
                || !FMath::IsFinite(P.Started) || !FMath::IsFinite(P.Changed) || !FMath::IsFinite(P.CooldownUntil)
                || P.Started < 0. || P.Started > Time.ServerTimeSeconds || P.Changed < 0. || P.Changed > Time.ServerTimeSeconds
                || !FMath::IsFinite(P.CorridorWidth) || P.CorridorWidth <= 0.
                || P.Points.ContainsByPredicate([](const FVector& Point) { return Point.ContainsNaN(); }))
                return Reject(TEXT("invalid journey geometry or clock"));
            PlansById.Add(P.Id, &P);
        }
        for (const auto& V : Agents)
        {
            if (!V.Journey.bActive || V.Vitals.HP <= 0.) continue;
            const auto* P = PlansById.FindRef(V.Journey.PlanId);
            if (V.bFauna || V.Species != TEXT("Herbivore") || !P || UEcoHerdMigrationSubsystem::IsTerminal(P->State)
                || P->HerdId != V.Journey.PersistentHerdId || !P->Members.Contains(V.Id)
                || !P->Points.IsValidIndex(V.Journey.Waypoint) || V.Journey.Goal.ContainsNaN()
                || !FMath::IsFinite(V.Journey.LastProgressTime) || !FMath::IsFinite(V.Journey.BestDistance)
                || V.Travel.State != EEcoResidenceState::Traveling || V.Travel.TargetRegionId != P->Destination)
                return Reject(TEXT("invalid active journey membership or waypoint"));
        }
        TSet<int64> Registered;
        for(const auto& Pair:RegionalStates){const auto& R=Pair.Value;
            if(!RegionNames.Contains(Pair.Key)||R.Initial<0||R.KeepFloor<0||R.KeepFloor>R.Initial
                ||!FMath::IsFinite(R.NextDeparture)||!FMath::IsFinite(R.ShortageSince)||!FMath::IsFinite(R.RecoverySince))return Reject(TEXT("invalid regional migration state"));
            for(const int64 Id:R.Residents){
                // Removed/dead residents may remain until the next completed reconcile; cleanup is deterministic.
                if(Id<=0||Registered.Contains(Id))return Reject(TEXT("duplicate regional registration"));Registered.Add(Id);
            }
            TSet<int64> Approved;for(const int64 Id:R.Approved){if(Id<=0||Approved.Contains(Id))return Reject(TEXT("duplicate regional approval"));Approved.Add(Id);}
            if(R.bEpisode&&R.Approved.Num()>R.Initial-R.KeepFloor)return Reject(TEXT("regional episode budget exceeded"));
        }
        // Prepare new entities before destroying anything. Roll back preparation on
        // allocation failure; malformed/incompatible snapshots never touch live state.
        const auto OldOwned=S.Owned;const auto OldTotals=S.SpeciesTotals;const int64 OldBirths=S.SuccessfulBirths,OldAllocator=E->NextStableAgentId;
        const auto PreparationTime=Clock->GetServerTime();
        TArray<FMassEntityHandle> NewEntities;
        for(const auto& V:Agents){TArray<FVector> Position{V.Transform.GetLocation()};
            const int32 Created=V.bFauna?S.SpawnFauna(V.Region,*S.FindFauna(V.Species),Position,PreparationTime)
                :S.Spawn(V.Region,1,V.Species==TEXT("Wolf"),PreparationTime,&Position);
            if(Created!=1){
                if(!NewEntities.IsEmpty())EM.BatchDestroyEntities(NewEntities);S.Owned=OldOwned;S.SpeciesTotals=OldTotals;S.SuccessfulBirths=OldBirths;E->NextStableAgentId=OldAllocator;
                return Reject(TEXT("entity preparation failed; previous world retained"));
            }
            NewEntities.Add(S.Owned.Last());
        }
        for(const auto Entity:OldOwned)if(auto* Shelters=W->GetSubsystem<UEcoShelterSubsystem>())Shelters->ReleaseAgentReservations(EM.GetFragmentDataChecked<FEcoIdentityFragment>(Entity).StableAgentId);
        if(!OldOwned.IsEmpty())EM.BatchDestroyEntities(OldOwned);S.Owned=NewEntities;
        // Commit the prevalidated ledger atomically in this serialized GT operation.
        TArray<uint8> LedgerBytes;{FMemoryWriter MW(LedgerBytes);FObjectAndNameAsStringProxyArchive Ar(MW,false);Ledger(Ar,*Staged);}
        {FMemoryReader MR(LedgerBytes);FObjectAndNameAsStringProxyArchive Ar(MR,false);Ledger(Ar,*E);}
        E->ResourceEpoch=NewEpoch;E->PendingSpawns.Reset();E->ResourceLedger.Reset();E->bResourceStepOpen=false;E->bFeedingResolved=false;
        Clock->Current=Time;Clock->Current.WorldEpoch=NewEpoch;Clock->bRunning=true;
        if (auto* Footsteps = S.GetWorld()->GetSubsystem<UEcoDeerFootstepHabituation>()) Footsteps->ResetSession();
        N->GlobalT=GlobalT;N->Clock=NativeClock;N->ClockPhase=Phase;
        N->PendingStaticTangents.Reset();N->ReservedStaticTangents.Reset();
        for(auto& R:Regions){auto* C=N->FindContext(R.Id);C->Sim=MoveTemp(R.Sim);C->ResourceReceiptSequence=R.Sequence;C->StartFood=R.StartFood;C->MovementTraces=MoveTemp(R.Traces);
            C->KnownHumanDanger=R.HumanDanger;
            C->AdoptedDeer=R.AdoptedDeer;C->AdoptedWolves=R.AdoptedWolves;
            C->CoverGroundZ=MoveTemp(R.CoverGround);C->CoverShelterIndices=MoveTemp(R.ReboundShelters);C->CoverRegistrations=MoveTemp(R.ReboundRegistrations);
            W->GetSubsystem<UEcologyWorldSubsystem>()->GetRegion(R.Id)->SetEnvironmentState(R.Environment);
            C->MovementTraces.Rebuild();
            C->LastStepFoodEaten=C->Sim.Stats.FoodEaten;C->LastLogStats=C->Sim.Stats;C->LastLogT=GlobalT;C->RecentEaten.Reset();}
        for(const auto& Pair:RulesOnlyEnvironment)
            W->GetSubsystem<UEcologyWorldSubsystem>()->GetRegion(Pair.Key)->SetEnvironmentState(Pair.Value);
        Herds->ActiveHerds.Reset();Herds->HerdSpeciesIndices.Reset();Herds->FreeSlots.Reset();Herds->NextPersistentHerdId=NextHerd;
        TMap<int64,int32> HerdIndices;
        for(const auto& H:SavedHerds){FEcoHerdRuntimeData Data;Data.PersistentHerdId=H.Id;Data.RuntimeIndex=Herds->ActiveHerds.Num();Data.Center=H.Center;
            HerdIndices.Add(H.Id,Data.RuntimeIndex);Herds->ActiveHerds.Add(Data);Herds->HerdSpeciesIndices.Add(E->SpeciesIds.Find(H.Species));}
        Herds->InjectedAlarms.Init({},SavedHerds.Num());Herds->ObservedAlarms.Init({},SavedHerds.Num());Herds->NativeV3Alarms.Init({},SavedHerds.Num());
        Journeys->RegionalStates=MoveTemp(RegionalStates);Journeys->Plans=MoveTemp(Plans);Journeys->ShortageSince=MoveTemp(Shortage);Journeys->NextPlanAttempt=MoveTemp(Attempts);Journeys->NextPlan=NextPlan;
        Journeys->KnownHabitats=MoveTemp(HabitatReports);
        for(int32 I=0;I<Agents.Num();++I){const auto& V=Agents[I];const auto Entity=NewEntities[I];
            auto& Identity=EM.GetFragmentDataChecked<FEcoIdentityFragment>(Entity);Identity.StableAgentId=V.Id;Identity.SpeciesId=V.Species;Identity.SpeciesRuntimeIndex=E->SpeciesIds.Find(V.Species);
            auto& Region=EM.GetFragmentDataChecked<FEcoRegionFragment>(Entity);Region.CurrentRegionId=V.Region;Region.CurrentRegionIndex=E->GetRegionRuntimeIndex(V.Region);
            EM.GetFragmentDataChecked<FTransformFragment>(Entity).GetMutableTransform()=V.Transform;
            if(auto* Reset=EM.GetFragmentDataPtr<FEcoMovementDiscontinuityFragment>(Entity))Reset->Revision=ResetRevision;
            EM.GetFragmentDataChecked<FEcoVitalsFragment>(Entity)=V.Vitals;auto& Runtime=EM.GetFragmentDataChecked<FEcoVitalsRuntimeFragment>(Entity);Runtime=V.Runtime;Runtime.WorldEpoch=NewEpoch;
            EM.GetFragmentDataChecked<FEcoLifetimeFragment>(Entity)=V.Lifetime;EM.GetFragmentDataChecked<FEcoDeathFragment>(Entity)=V.Death;
            EM.GetFragmentDataChecked<FEcoCreatureLifecycleFragment>(Entity)=V.Lifecycle;
            if(auto* Motion=EM.GetFragmentDataPtr<FMassVelocityFragment>(Entity))Motion->Value=V.Velocity;
            auto& T=EM.GetFragmentDataChecked<FEcoTravelFragment>(Entity);T=V.Travel;T.TargetRegionIndex=E->GetRegionRuntimeIndex(T.TargetRegionId);
            if(V.bFauna){
                auto& F=EM.GetFragmentDataChecked<FEcoFaunaFragment>(Entity);
                F=V.Fauna;
                // Hearing cursors are local to the new noise service; resolved memories survive.
                F.LastHeardFootstep=0;
                if(V.Vitals.HP<=0)EM.RemoveTagFromEntity(Entity,FEcoAliveTag::StaticStruct());
                continue;
            }
            auto& Link=EM.GetFragmentDataChecked<FEcoIntegratedV3Fragment>(Entity);Link=V.Link;Link.ContextIndex=N->FindContext(V.Region)->Index;
            if(auto* J=EM.GetFragmentDataPtr<FEcoHerdTravelFragment>(Entity)){*J=V.Journey;J->MembershipUntil=J->bActive?W->GetTimeSeconds()+10:0;}
            if(auto* Member=EM.GetFragmentDataPtr<FEcoHerdMemberFragment>(Entity))Member->HerdRuntimeIndex=HerdIndices.Contains(V.Herd)?HerdIndices.FindChecked(V.Herd):INDEX_NONE;
            if(auto* B=EM.GetFragmentDataPtr<FEcoHerbivoreBodyV3Fragment>(Entity)){
                B->Body=V.Body;EM.GetFragmentDataChecked<FEcoPerceptionCacheFragment>(Entity).Perception=V.Perception;
                auto& Behavior=EM.GetFragmentDataChecked<FEcoBehaviorStateFragment>(Entity);Behavior.Rep=V.Rep;Behavior.Decision=V.Decision;Behavior.SyncSummary(V.Control);
                EM.GetFragmentDataChecked<FEcoControlOutFragment>(Entity).Control=V.Control;
            }else {
                auto& Wolf=EM.GetFragmentDataChecked<FEcoThreatStateFragment>(Entity).Agent;Wolf=V.Wolf;
                // These are one-step prey array indices, never persistent identity.
                Wolf.State.Target=-1;Wolf.Last.Target=-1;Wolf.Last.bHasTarget=false;
            }
            if(V.Vitals.HP<=0)EM.RemoveTagFromEntity(Entity,FEcoAliveTag::StaticStruct());
        }
        S.Step=Step;S.SuccessfulBirths=Successful;S.CommittedDeaths=Deaths;S.LastResourceTime=ResourceTime;S.NextMigrationTime=MigrationTime;
        S.FaunaMotionTime=S.FaunaSpecies.IsEmpty()?-1.:EcoFaunaMotionClock::CompletedTimeAt(Time.ServerTimeSeconds);
        S.AuthorityClockWorldOrigin=S.GetWorld()->GetTimeSeconds()-Time.ServerTimeSeconds;
        S.GameplayReasons.Reset();
        S.FaunaFoodIntents.Reset();
        S.FaunaExperience = MoveTemp(Experiences);
        S.EncounterMeals.Reset();
        S.ActiveFoodVisits.Reset();
        S.ResetFaunaInteractions();
        S.PendingEncounterThreats.Reset();
        S.FaunaSocialOffers.Reset();
        S.FaunaSocialPresentation.Reset();
        S.PendingBirths=MoveTemp(Births);S.NextBirthScan=BirthScan;S.SpeciesTotals=MoveTemp(Totals);S.CompletedTime=Completed;S.CompletedTime.WorldEpoch=NewEpoch;
        S.FaunaBirths=MoveTemp(FaunaBirths);S.NextFaunaBirthScan=FaunaBirthScan;
        S.FaunaCarcasses=MoveTemp(FaunaCarcasses);S.FaunaScent=MoveTemp(FaunaScent);
        S.FaunaPatchStock=MoveTemp(PatchStock);S.LastFaunaPatchUpdate=PatchUpdate;
        S.FaunaLocalSoilMoisture=MoveTemp(PatchSoilMoisture);
        S.LastHerbRecovery=MoveTemp(HerbRecovery);S.LastWolfRecovery=MoveTemp(WolfRecovery);S.PendingRecoveries.Reset();
        S.LastFaunaRecovery = MoveTemp(FaunaRecovery);
        S.ResetCombat();S.StrikeSequence=StrikeSerial;S.PlayerStrikes.Reset();
        S.CancelDeerFeedsForRestore();
        if (auto* Learning = W->GetSubsystem<UEcoDeerEncounterLearning>())
            Learning->ResetForRestore();
        const bool Valid=S.BuildAgentLookup()&&S.ReconcilePopulation();if(!Valid){S.FailRuntime(TEXT("Checkpoint commit invariant"));return false;}
        S.PublishForageVisuals();
        S.UpdatePresentationAndNoise(0);S.PublishSummary();
        UE_LOG(LogTemp,Log,TEXT("[EcoCheckpoint] Loaded Slot=%s Agents=%d Step=%lld Native=%lld Epoch=%d TransientShelterLeasesCancelled=1"),*Slot,Agents.Num(),Step,GlobalT,NewEpoch);
        for(const auto& R:Regions)
            UE_LOG(LogTemp,Log,TEXT("[EcoCheckpoint] LoadedRegion=%s Food=%.9f"),*R.Id.ToString(),N->FindContext(R.Id)->Sim.Food.Total());
        return true;
    }
};

bool AEcoCreatureIntegrationSpawner::SaveEcosystem(const FString& Slot){return FEcoEcosystemCheckpoint::Run(*this,Slot,false);}
bool AEcoCreatureIntegrationSpawner::LoadEcosystem(const FString& Slot){return FEcoEcosystemCheckpoint::Run(*this,Slot,true);}
static FAutoConsoleCommandWithWorldAndArgs SaveEco(TEXT("eco.Ecosystem.Save"),TEXT("Checkpoint the ready authority world: <local-slot>"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args,UWorld* W){if(W&&Args.Num()==1)for(TActorIterator<AEcoCreatureIntegrationSpawner> It(W);It;++It){It->SaveEcosystem(Args[0]);break;}}));
static FAutoConsoleCommandWithWorldAndArgs LoadEco(TEXT("eco.Ecosystem.Load"),TEXT("Validate then restore life-v1 checkpoint: <local-slot>"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args,UWorld* W){if(W&&Args.Num()==1)for(TActorIterator<AEcoCreatureIntegrationSpawner> It(W);It;++It){It->LoadEcosystem(Args[0]);break;}}));
