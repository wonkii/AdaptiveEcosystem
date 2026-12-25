#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "AdaptiveEcosystemGameMode.h"
#include "AI/Policy/EcoWorldProviders.h"
#include "Core/EcoMigrationTypes.h"
#include "Core/EcoDeerPlayerExperience.h"
#include "Core/EcoSurvivalTypes.h"
#include "Core/EcoCombatTypes.h"
#include "AI/Behavior/EcoSpeciesAIProfile.h"
#include "Core/EcoBehaviorReasonHistory.h"
#include "Ecology/EcoSpawnSchedule.h"
#include "Mass/EntityHandle.h"
#include "Creature/Representation/EcoCreatureRepresentationActor.h"
#include "Creature/Representation/EcoCreatureCoatPalette.h"
#include "Creature/Runtime/EcoFauna.h"
#include "Creature/Runtime/EcoFaunaExperience.h"
#include "Creature/Runtime/EcoFaunaSocial.h"
#include "EcoCreatureIntegrationSpawner.generated.h"

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FEcoRuntimeSample, float, DeltaSeconds);

class UMassEntityConfigAsset;
struct FMassEntityManager;
class AEcologyRegion;
class UWorldPartitionStreamingSourceComponent;
class UEcoFootstepAudioSet;
class AEcoVegetationField;
class AEcoForagePatchVisual;
class UEcoNaturalHabitatProfile;
class APawn;
class AController;
class AEcoCreatureHitProxy;
class UEcoMeleeHitComponent;
class UEcoPolicyV3IntegratedStepProcessor;
class UEcoPolicyV3IntegratedVisualProcessor;
namespace EcoThreatV3 { struct FThreatStepInput; }
struct FEcoV3RegionContext;
struct FEcoDeathOutcome;
struct FRegionEcologyState;

enum class EEcoAdaptiveRoutine : uint16
{
    DeerMeal = 1 << 0,
    WolfMeal = 1 << 1,
    FaunaMeal = 1 << 2,
    ThreatVision = 1 << 3,
    ShelterApproach = 1 << 4,
    Roam = 1 << 5,
    RoutineSprint = 1 << 6,
    PreyValue = 1 << 7,
    PursuitLimit = 1 << 8,
    All = (1 << 9) - 1
};

USTRUCT(BlueprintType)
struct FEcoCreatureSpawnGroup
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere) FName RegionId = TEXT("Forest_A");
	UPROPERTY(EditAnywhere, meta=(ClampMin="0")) int32 Herbivores = 8;
	UPROPERTY(EditAnywhere, meta=(ClampMin="0")) int32 Wolves = 1;
	/** Use these regional founder counts when preparing the regular Native v3 stage. */
	UPROPERTY(EditAnywhere, Category="Creature|V3") bool bUseAuthoredV3Population = false;
	/** Keep authored rule-driven fauna without creating a Native v3 stage for this group. */
	UPROPERTY(EditAnywhere, Category="Creature|V3") bool bRulesOnly = false;
	/** A rules-only ground corridor. Evaluate food in the next habitat beyond this group. */
	UPROPERTY(EditAnywhere, Category="Creature|Fauna", meta=(EditCondition="bRulesOnly")) bool bFaunaTransit = false;
	/** World-space authored candidates. Empty arrays retain the original demo arrangement. */
	UPROPERTY(EditAnywhere) TArray<FVector> HerbivoreSpawnPoints;
	UPROPERTY(EditAnywhere) TArray<FVector> WolfSpawnPoints;
    UPROPERTY(EditAnywhere) TArray<FEcoFaunaPlacement> Fauna;
	/** Spatial distribution hint only; regional FoodAmount remains the authority. */
	UPROPERTY(EditAnywhere) bool bUseFoodPatchPosition = false;
	UPROPERTY(EditAnywhere) FVector FoodPatchPosition = FVector::ZeroVector;
	UPROPERTY(EditAnywhere) FEcoSpawnScheduleSettings Schedule;
};

/** Separate opt-in level coordinator. Existing M3 bootstrap/guards remain intact. */
UCLASS(Blueprintable)
class ADAPTIVEECOSYSTEM_API AEcoCreatureIntegrationSpawner : public AActor,
	public IEcoWorldFoodProvider, public IEcoWorldCoverProvider
{
	GENERATED_BODY()
public:
	AEcoCreatureIntegrationSpawner();
    /** Passive diagnostics at completed runtime boundaries, including headless servers. */
    UPROPERTY(BlueprintAssignable, Category="Creature|Inspection") FEcoRuntimeSample OnRuntimeSample;
    void RecordGameplayReason(int64 Agent, FName Region, double At, FName Reason,
        int64 RelatedAgent=0, double Amount=0, FName ResourceId=NAME_None);
    const FEcoBehaviorReasonHistory* FindGameplayReasons(int64 Agent) const { return GameplayReasons.Find(Agent); }
    /** Authority-only food stock for inspection and controlled map verification. */
    UFUNCTION(BlueprintPure, Category="Creature|Inspection")
    bool InspectFaunaHabitatStock(FName PatchId, float& Stock) const;
    /** Read the Native wolves and their local carrion at a completed authority boundary. */
    UFUNCTION(BlueprintCallable, Category="Creature|Inspection")
    FString CaptureNativeWolfForage(FName Region) const;
    /** The authoritative soil input used by an opted-in land forage patch. */
    UFUNCTION(BlueprintPure, Category="Creature|Vegetation")
    bool InspectFaunaForageSoilMoisture(FName PatchId, double& Moisture) const;
    /** Short-lived preference among candidates that pass the authority's ordinary food checks. */
    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="Creature|Fauna")
    bool SubmitFaunaFoodIntent(int64 AgentId, EEcoFaunaFoodIntent Kind, int64 TargetAgentId, FName PatchId);
	UPROPERTY(EditAnywhere, Category="Creature|Config") EEcoEnabledSpecies EnabledSpecies = EEcoEnabledSpecies::Both;
    /** 0 = off, 1 = record, 2 = record and influence eligible resource candidates. */
    UPROPERTY(EditAnywhere, Category="Creature|Fauna", meta=(ClampMin="0", ClampMax="2"))
    int32 FaunaExperienceMode = 0;
    /** 0 = off, 1 = record feeding visits, 2 = also use their outcomes at eligible feeding choices. */
    UPROPERTY(EditAnywhere, Category="Creature|Fauna", meta=(ClampMin="0", ClampMax="2"))
    int32 FaunaFoodVisitMode = 0;
    /** Server-side interspecies signals and local defense. 1 observes, 2 also changes eligible actions. */
    UPROPERTY(EditAnywhere, Category="Creature|Fauna", meta=(ClampMin="0", ClampMax="2"))
    int32 FaunaInteractionMode = 0;
    bool BlocksFaunaCapture(int64 Hunter, int64 Prey, const FVector& Start, const FVector& End, double Now,
        bool bCommitContact = true);
    void RecordFaunaExperience(int64 AgentId, const FEcoExperienceKey& Key, double Now,
        EEcoExperienceOutcome Outcome = EEcoExperienceOutcome::Completed);
    bool RecordsFaunaExperience() const { return bAuthorityWorld && FaunaExperienceMode > 0; }
    bool RecordsFoodVisits() const { return bAuthorityWorld && FaunaFoodVisitMode > 0; }
    const FEcoFaunaExperience* FindFaunaExperience(int64 AgentId) const { return FaunaExperience.Find(AgentId); }
    void RecordFaunaAssociation(int64 AgentId, int64 OtherId, double Now, bool bCareOrBirth);
    void ObservePlantMeal(int64 AgentId, FName Region, FIntVector ResourceCell, const FVector& Position,
        double Now, double Paid, double Requested, double StockBefore, double AllocationDemand = 0.);
    double RankPlantEncounter(int64 AgentId, FName Region, FIntVector ResourceCell,
        const FVector& Position, double Now) const;
    double RankPlantVisit(int64 AgentId, FName Region, FIntVector ResourceCell, double Now) const;
    void ObserveEncounterThreat(const FMassEntityManager& Manager, int64 PreyId, int64 HunterId,
        FName Region, const FVector& Position, double Now);
	UPROPERTY(EditAnywhere, Category="Creature|Config") bool bEnableSpeciesAIFixtures = false;
	UPROPERTY(EditAnywhere, Category="Creature|V3") bool bUseV3Policy = false;
	UPROPERTY(EditAnywhere, Category="Creature|V3", meta=(ClampMin="1",ClampMax="128")) int32 V3DeerPerRegion = 48;
	/** Copy-level opt-in: consume only authored shelter anchors. */
	UPROPERTY(EditAnywhere, Category="Creature|V3") bool bV3UseAuthoredShelters = false;
	/** 11-05 island stage (Docs/RL_Policy/ISLAND_STAGE.md): integrated v3 turns the single group region into one island-wide square world with a land/water mask.
	 *  Default false; only the owned copy map /Game/EcoTest/Maps/LV_EcoV3_Island sets it. Console eco.IntegratedV3.Island 0/1 overrides. */
	UPROPERTY(EditAnywhere, Category="Creature|V3") bool bV3IslandStage = false;
	/** Owned-map opt-in; does not change other maps or policy schemas. */
	UPROPERTY(EditAnywhere, Category="Creature|Vegetation") bool bEnableVegetation = false;
	/** Publish and display the native food grid even when soil simulation is disabled. */
	UPROPERTY(EditAnywhere, Category="Creature|Vegetation") bool bEnableFoodGrass = false;
    /** Owned scene opt-in: deterministic diversity, observed encounters and conditional offspring. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="Creature|Life") bool bEnableEcosystemLife = false;
    UPROPERTY(EditAnywhere, Category="Creature|Deer Player Experience") bool bEnableDeerFootstepHabituation = false;
    /** Filename under EcoBrains. An empty filename uses the original habituation mode. */
    UPROPERTY(EditAnywhere, Category="Creature|Deer Player Experience") FString DeerFootstepHeadFile;
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableAdaptiveRoutines = false;
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableHeritableFlightSpeed = false;
    bool UsesHeritableFlightSpeed() const { return bEnableEcosystemLife && bEnableHeritableFlightSpeed; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableHeritableFaunaMaintenance = false;
    bool UsesHeritableFaunaMaintenance() const { return bEnableEcosystemLife && bEnableHeritableFaunaMaintenance; }
    bool UsesFunctionalTraits() const { return bEnableEcosystemLife && bEnableFunctionalTraits; }
    bool bEnableFunctionalTraits = false;
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableAquaticNurseryApproach = false;
    bool UsesAquaticNurseryApproach() const { return bEnableEcosystemLife && bEnableAquaticNurseryApproach; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableFaunaBreedingOpportunity = false;
    bool UsesFaunaBreedingOpportunity() const { return bEnableEcosystemLife && bEnableFaunaBreedingOpportunity; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnablePredatorContinuity = false;
    bool UsesPredatorContinuity() const { return bEnableEcosystemLife && bEnablePredatorContinuity; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableNativeWolfProvisioning = false;
    bool UsesNativeWolfProvisioning() const { return bEnableEcosystemLife && bEnableNativeWolfProvisioning; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableNativeWolfBirthAfterSeparation = false;
    bool UsesNativeWolfBirthAfterSeparation() const { return bEnableEcosystemLife && bEnableNativeWolfBirthAfterSeparation; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableCoveredRefugeForage = false;
    bool UsesCoveredRefugeForage() const { return bEnableEcosystemLife && bEnableCoveredRefugeForage; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableCoveredRefugeMealRotation = false;
    bool UsesCoveredRefugeMealRotation() const { return UsesCoveredRefugeForage() && bEnableCoveredRefugeMealRotation; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableAquaticPatchMealRotation = false;
    bool UsesAquaticPatchMealRotation() const { return bEnableEcosystemLife && bEnableAquaticPatchMealRotation; }
    UPROPERTY(EditAnywhere, Category="Creature|Life") bool bEnableLandPlantMealRotation = false;
    bool UsesLandPlantMealRotation() const { return bEnableEcosystemLife && bEnableLandPlantMealRotation; }
    uint16 GetAdaptiveRoutineMask() const
    {
        return bEnableEcosystemLife
            ? AdaptiveRoutineOverride.Get(bEnableAdaptiveRoutines ? uint16(EEcoAdaptiveRoutine::All) : 0) : 0;
    }
    bool UsesAdaptiveRoutine(EEcoAdaptiveRoutine Rule) const { return (GetAdaptiveRoutineMask() & uint16(Rule)) != 0; }
    /** Explicit level opt-in; null preserves all legacy/life-v2 habitat and safety rules. */
    UPROPERTY(EditAnywhere, Category="Creature|Habitat") TObjectPtr<UEcoNaturalHabitatProfile> NaturalHabitatProfile;
    UPROPERTY(EditAnywhere, Category="Creature|Habitat") TMap<FName,TObjectPtr<UEcoNaturalHabitatProfile>> RegionHabitatProfiles;
	UPROPERTY(EditAnywhere, Category="Creature|Vegetation") TSubclassOf<AEcoVegetationField> VegetationFieldClass;
	bool IsSpeciesEnabled(bool bPredator) const
	{ return EnabledSpecies == EEcoEnabledSpecies::Both || (bPredator ? EnabledSpecies == EEcoEnabledSpecies::WolfOnly : EnabledSpecies == EEcoEnabledSpecies::DeerOnly); }
	virtual void PostInitializeComponents() override;
	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	UPROPERTY(EditAnywhere, Category="Creature|Config") TObjectPtr<UMassEntityConfigAsset> HerbivoreConfig;
	UPROPERTY(EditAnywhere, Category="Creature|Config") TObjectPtr<UMassEntityConfigAsset> WolfConfig;
	UPROPERTY(EditAnywhere, Category="Creature|Visual") TSubclassOf<AEcoCreatureRepresentationActor> HerbivoreActorClass;
	UPROPERTY(EditAnywhere, Category="Creature|Visual") TSubclassOf<AEcoCreatureRepresentationActor> WolfActorClass;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Creature|Visual") TObjectPtr<UEcoCreatureCoatPalette> CoatPalette;
    const UEcoCreatureCoatPalette* GetCoatPalette() const { return CoatPalette; }
    bool UsesCoatSelection() const;
    double CoatDetectionRange(FName Species, FName Region, double Coat) const;
	/** Shared presentation/noise tuning; cadence remains per logical agent and per local visual. */
	UPROPERTY(EditAnywhere, Category="Creature|Audio") TObjectPtr<UEcoFootstepAudioSet> FootstepAudioSet;
	UPROPERTY(EditAnywhere, Category="Creature|Population") TArray<FEcoCreatureSpawnGroup> Groups;
    /** Empty in legacy maps. Grounded residents share the spatial food ledger and Mass presentation. */
    UPROPERTY(EditAnywhere, Category="Creature|Population") TArray<FEcoFaunaSpecies> FaunaSpecies;
    UPROPERTY(EditAnywhere, Category="Creature|Population", meta=(ClampMin="0", ClampMax="3")) int32 FaunaHabitatStage = 0;
    UPROPERTY(EditAnywhere, Category="Creature|Population") TArray<FEcoFaunaHabitatPatch> FaunaHabitatPatches;
    /** Use the existing Native soil moisture at a land forage patch's center when available. */
    UPROPERTY(EditAnywhere, Category="Creature|Vegetation") bool bUseNativeSoilForFaunaForage = false;
    UPROPERTY(EditAnywhere, Category="Creature|Movement") TArray<FEcoFaunaPerch> FaunaPerches;
    UPROPERTY(EditAnywhere, Category="Creature|Population") TArray<FEcoFaunaCoolingSite> FaunaCoolingSites;
    UPROPERTY(EditAnywhere, Category="Creature|Population") FEcoFaunaPersistenceSettings FaunaPersistence;
	UPROPERTY(EditAnywhere, Category="Creature|Population", meta=(ClampMin="1",ClampMax="512")) int32 GlobalPopulationLimit = 128;
	UPROPERTY(EditAnywhere, Category="Creature|Time", meta=(ClampMin="1")) double DaySeconds = 60;
	UPROPERTY(EditAnywhere, Category="Creature|Time", meta=(ClampMin="1")) double NightSeconds = 60;
	UPROPERTY(EditAnywhere, Category="Creature|Migration") FEcoMigrationSettings Migration;
    /** Separate opt-in for shared native-v3 herd journeys; legacy per-agent migration remains guarded. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Creature|Migration") bool bEnableHerdJourneys=false;
	UPROPERTY(EditAnywhere, Category="Creature|Population") bool bEnableWaves = false;
	UPROPERTY(EditAnywhere, Category="Creature|Streaming") bool bUseHabitatStreaming = false;
	UPROPERTY(EditAnywhere, Category="Creature|Streaming", meta=(ClampMin="3000", Units="cm")) float HabitatStreamingRadius = 10000.0f;
	UPROPERTY(VisibleAnywhere, Category="Creature|Streaming") TObjectPtr<UWorldPartitionStreamingSourceComponent> HabitatStreamingSource;
	UPROPERTY(EditAnywhere, Category="Creature|Vitals", meta=(ClampMin="0")) float EnergyDrainPerSecond = 1.0f;
	UPROPERTY(EditAnywhere, Category="Creature|Vitals", meta=(ClampMin="0")) float EnergyPerFood = 5.0f;
	/** Preserve the former Creature defaults; Box has its own baseline settings. */
	UPROPERTY(EditAnywhere, Category="Creature|Vitals", meta=(ClampMin="0")) double StarvationGraceSeconds = 0.0;
	UPROPERTY(EditAnywhere, Category="Creature|Vitals", meta=(ClampMin="0.01")) float StarvationDamagePerSecond = 5.0f;
	/** Opt-in predator metabolism. Disabled by default to preserve the existing demonstration. */
	UPROPERTY(EditAnywhere, Category="Creature|Predator") bool bEnablePredatorSurvival = false;
	UPROPERTY(EditAnywhere, Category="Creature|Predator", meta=(ClampMin="0")) float PredatorEnergyDrainPerSecond = 1.0f;
	UPROPERTY(EditAnywhere, Category="Creature|Predator", meta=(ClampMin="0")) float PredatorEnergyPerCapture = 25.0f;
	UPROPERTY(EditAnywhere, Category="Creature|Pressure") bool bEnablePopulationPressure = true;
	UPROPERTY(EditAnywhere, Category="Creature|Pressure") FEcoOvercrowdingSettings PopulationPressure;
	UPROPERTY(EditAnywhere, Category="Creature|Scheduling", meta=(ClampMin="1",ClampMax="32")) int32 MaxCatchUpSteps = 8;
	UPROPERTY(EditAnywhere, Category="Creature|Visual", meta=(ClampMin="0",ClampMax="1")) float InterpolationDelaySeconds = 0.1f;
	UPROPERTY(EditAnywhere, Category="Creature|Visual", meta=(ClampMin="0",ClampMax="200000",Units="cm")) float HostVisualDistance = 20000.0f;
	/** Client camera-to-creature 3D distance. 0 disables this local limit; Bubble relevance and Actor budgets still apply.
	 *  Hiding a visual never removes its server logical agent or changes the authority debug map. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Creature|Visual", meta=(ClampMin="0",ClampMax="200000",Units="cm")) float ClientVisualDistance = 1000.0f;
	/** Experimental policy scheduling only. Off by default until the scale fixture is measured. */
	UPROPERTY(EditAnywhere, Category="Creature|Simulation LOD") bool bEnableSimulationLOD = false;
	UPROPERTY(EditAnywhere, Category="Creature|Simulation LOD", meta=(ClampMin="4000",Units="cm")) float FarSimulationDistance = 20000.0f;
	UPROPERTY(EditAnywhere, Category="Creature|Simulation LOD", meta=(ClampMin="1",ClampMax="8")) float FarPolicyIntervalMultiplier = 4.0f;
	UFUNCTION(BlueprintPure, Category="Creature") int32 GetVisualCount() const { return Visuals.Num(); }
	UFUNCTION(BlueprintPure, Category="Creature") bool IsRuntimeReady() const { return bReady; }
	UFUNCTION(BlueprintCallable, Category="Creature|Diagnostics") void DumpRuntime(bool bDetails = false) const;
#if !UE_BUILD_SHIPPING
	void RequestVisibilityTrace(int64 StableAgentId);
#endif
    /** Explicit authority checkpoint. Slots are local Saved/Ecosystem names, not arbitrary paths. */
    UFUNCTION(BlueprintCallable, Category="Creature|Persistence") bool SaveEcosystem(const FString& Slot);
    UFUNCTION(BlueprintCallable, Category="Creature|Persistence") bool LoadEcosystem(const FString& Slot);
    /** Server-owned melee request; no client position, damage, target or outcome is accepted. */
    bool QueuePlayerStrike(APawn& Player);
    UPROPERTY(EditAnywhere, Category="Creature|Deer Player Experience")
    FEcoDeerPlayerExperienceSettings DeerPlayerExperience;
    UPROPERTY(EditAnywhere, Category="Creature|Deer Player Experience")
    bool bAllowDeerEncounterLearning = false;
    bool UsesDeerPlayerExperience() const;
    bool QueueDeerFeed(APawn& Player);
    bool HasPendingDeerFeeds() const { return !PendingDeerFeeds.IsEmpty(); }
    double OfferDeerFeed(int64 DeerId, const FEcoV3RegionContext& Context, FName Region, const FVector& Position,
        double AuthorityTime, bool bCanEat);
    void ResolveDeerFeed(int64 DeerId, FName Region, double GameTime, double EnergyFraction);
    /** Called exclusively by authoritative socket sweeps; the server reads damage from their data asset. */
    bool QueueComboContact(UEcoMeleeHitComponent& Source, AEcoCreatureHitProxy& Target, const FHitResult& Hit);
    bool QueueWeaponContact(class UEcoWeaponFireComponent& Source, AEcoCreatureHitProxy& Target, const FHitResult& Hit);
    void GetCombatCandidates(APawn& Player,int32& Epoch,TArray<int64>& Out) const;
    UFUNCTION(BlueprintPure, Category="Creature|Combat") FEcoCombatDiagnostics GetCombatDiagnostics() const;
    UPROPERTY(EditAnywhere, Category="Creature|Combat") bool bEnablePlayerCombat = false;
    UPROPERTY(EditAnywhere, Category="Creature|Combat", meta=(ClampMin="500", ClampMax="5000")) float HitProxyDistance = 1800.f;
    UPROPERTY(EditAnywhere, Category="Creature|Combat", meta=(ClampMin="1", ClampMax="512")) int32 MaxHitProxies = 256;
    UPROPERTY(EditAnywhere, Category="Creature|Combat", meta=(ClampMin="0", ClampMax="200")) float WolfPlayerDamage = 20.f;
    UPROPERTY(EditAnywhere, Category="Creature|Combat") bool bEnableRuleFaunaPlayerAmbush = false;
    /** Native threat hook supplies movement intent only; damage is consumed outside Mass processing. */
    bool GuideWolfPlayerCombat(int64 Id, FEcoV3RegionContext& Context, const FVector& Position,
        const FVector& Heading, double Now, bool bAvailable, bool bProvoked, EcoThreatV3::FThreatStepInput& Input);
    /** Native movement keeps ownership. This query only selects a bounded, visible food destination. */
    bool SelectWolfCarrion(int64 WolfId, FName Region, const FVector& Position, bool bCanScavenge,
        double ApproachSpeedCmPerSecond, FVector& Out, double AuthoritySeconds = -1.);
    /** Explicit authority operation only; two founders in an empty population, never a natural birth. */
    UFUNCTION(BlueprintCallable,BlueprintAuthorityOnly,Category="Creature|Life") bool QueuePopulationRecovery(FName RegionId,bool bPredator);
    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="Creature|Life")
    bool QueueFaunaRecovery(FName RegionId, FName SpeciesId);
	/** Read-only authoring report. Never creates Entities, edits actors, or saves the level. */
	UFUNCTION(CallInEditor, BlueprintCallable, Category="Creature|Setup") void ValidateEditorSetup() const;
    /** Bounded, read-only test/production level survey; no resource or actor writes. */
    UFUNCTION(BlueprintPure,Category="Creature|Setup") FString CaptureHabitatAuthoringReport() const;
    /** Read-only authority snapshot for controlled population comparisons. */
    UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="Creature|Diagnostics")
    FString CapturePopulationTraits() const;
	virtual float GetFoodDensity(const FVector& Location, float Radius) const override;
	virtual FVector GetFoodGradient(const FVector& Location, float Radius) const override;
	virtual float ConsumeFood(const FVector& Location, float Amount) override;
	virtual float GetRecentPredation(const FVector& Location) const override;
	virtual float GetCoverDistance(const FVector& Location) const override;
	virtual FVector GetCoverDirection(const FVector& Location) const override;
	virtual bool IsInCover(const FVector& Location) const override;
private:
    bool UsesFaunaPersistence() const { return FaunaHabitatStage > 0 && FaunaPersistence.bEnabled; }
    TOptional<uint16> AdaptiveRoutineOverride;
    bool bFaunaPursuitFix = false;
    bool bFaunaCarrionAccess = true;
    bool bFaunaAttackAdvance = false;
    bool bFaunaFollowWounded = false;
    bool bAuditFaunaHunts = false;
    bool bAuditFaunaBirths = false;
    bool bAuditTraitOutcomes = false;
    bool UsesFaunaPursuitFix() const { return FaunaHabitatStage >= 3 && bFaunaPursuitFix; }
    bool UsesFaunaCarrionAccess() const { return FaunaHabitatStage >= 3 && bFaunaCarrionAccess; }
    bool UsesFaunaAttackAdvance() const { return FaunaHabitatStage >= 3 && bFaunaAttackAdvance; }
    bool UsesFaunaFollowWounded() const { return FaunaHabitatStage >= 3 && bFaunaFollowWounded; }
	friend struct FEcoEcosystemCheckpoint;
    friend class UEcoCreatureAnimationBuilder;
    friend struct FEcoCombatTestAccess;
	friend class UEcoPolicyV3IntegratedSubsystem;
	bool RegisterTemplates();
	bool CollectSetupIssues(TArray<FString>& Errors, TArray<FString>& Notes) const;
    bool ValidateFauna(TArray<FString>& Errors) const;
    bool RegisterFaunaTemplate();
    bool BuildFaunaPositions(FName RegionId, const FEcoFaunaPlacement& Placement, TArray<FVector>& Out,
        double SwimBodyScale = 1.) const;
    bool InitializeFaunaHabitat();
    void UpdateFaunaHabitatStock(double Now);
    void PublishForageVisuals();
    const FEcoFaunaHabitatPatch* FindFaunaShelter(FName Region, FName Species, const FVector& Position, double Range,
        float ApproachEyeHeight = 0.f, int64 ExperienceAgent = 0, double Now = 0.) const;
    TArray<float> FaunaPatchStock;
    TMap<FName, double> FaunaLocalSoilMoisture;
    TArray<TWeakObjectPtr<AEcoForagePatchVisual>> FaunaForageVisuals;
    double LastFaunaPatchUpdate = 0.;
    const FEcoFaunaSpecies* FindFauna(FName SpeciesId) const;
    struct FFaunaFoodIntent
    {
        EEcoFaunaFoodIntent Kind;
        FName Region, PatchId;
        int64 TargetAgentId;
        double IssuedAt;
    };
    TMap<int64, FFaunaFoodIntent> FaunaFoodIntents;
    TMap<int64, FEcoFaunaExperience> FaunaExperience;
    struct FFaunaHuntSignal
    {
        int64 Hunter = 0;
        int64 Source = 0;
        double At = -1.;
        FName Region;
        FName Species;
        EEcoEncounterMedium Medium = EEcoEncounterMedium::Ground;
        FVector Position = FVector::ZeroVector;
        FVector Escape = FVector::ZeroVector;
        FVector DirectEscape = FVector::ZeroVector;
        double DirectUntil = 0.;
    };
    struct FFaunaReaction
    {
        FFaunaHuntSignal Signal;
        double Until = -1.;
        double ConfirmUntil = -1.;
        FVector Escape = FVector::ZeroVector;
        FEcoEncounterKey Key;
        bool bApplied = false;
        bool bConfirmed = false;
    };
    struct FFaunaInterposition
    {
        int64 Prey = 0;
        int64 Hunter = 0;
        FName Region;
        FVector Position = FVector::ZeroVector;
        double Until = 0.;
        double CommitUntil = 0.;
        double RestUntil = 0.;
    };
    TMap<int64, FFaunaHuntSignal> FaunaHuntSignals;
    TMap<int64, FFaunaReaction> FaunaReactions;
    TMap<int64, FFaunaInterposition> FaunaInterpositions;
    struct FFamilyGuardWatch
    {
        int64 Child = 0;
        int64 Witness = 0;
        double Until = 0.;
    };
    // A local, short-lived sighting keyed by the predator. This does not authorize contact.
    TMap<int64, FFamilyGuardWatch> FamilyGuardWatches;
    double NextFaunaInteractionScan = 0.;
    void UpdateFaunaInteractions(FMassEntityManager& Manager, double Now, float Darkness);
    void ObservePlayerDamageWitnesses(FMassEntityManager& Manager, FMassEntityHandle Victim,
        const FVector& VictimPosition, const APawn& Attacker, const FEcoServerTimeSnapshot& Time);
    const FFaunaReaction* ReadFaunaReaction(int64 Agent, FName Region, EEcoEncounterMedium Medium, double Now) const;
    void ApplyFaunaReaction(int64 Agent, double Now);
    double ProtectionPreference(int64 Agent, int64 Neighbor, FName Region, FName NeighborSpecies, double Now) const;
    FVector DirectFaunaWaterEscape(int64 Agent, FName Region, double Now) const;
    double InteractionFoodFactor(int64 Agent, FName Region, EEcoEncounterMedium Medium, const FVector& Position, double Now) const;
    void ObserveFaunaReactionMeal(int64 Agent, FName Region, double Now, double Paid);
    void ResetFaunaInteractions();
    struct FEncounterResource
    {
        EEcoEncounterKind Kind;
        EEcoEncounterMedium Medium;
        FName Region;
        FName Site;
        FIntVector Cell = FIntVector::ZeroValue;
        int64 Instance = 0;
        FEcoEncounterKey Against(FName OtherSpecies) const
        {
            return {Kind, Medium, Region, OtherSpecies, Site, Kind == EEcoEncounterKind::Carrion ? FIntVector::ZeroValue : Cell};
        }
        bool operator==(const FEncounterResource&) const = default;
        friend uint32 GetTypeHash(const FEncounterResource& Key)
        {
            return HashCombine(HashCombine(GetTypeHash(Key.Region), GetTypeHash(Key.Site)),
                HashCombine(GetTypeHash(Key.Cell), HashCombine(GetTypeHash(Key.Instance),
                    uint32(Key.Kind) * uint32(EEcoEncounterMedium::Count) + uint32(Key.Medium))));
        }
    };
    struct FEncounterMeal
    {
        int64 AgentId;
        FName Species;
        double At;
        double Paid;
        FVector Position;
    };
    struct FPendingEncounterThreat
    {
        FEcoEncounterKey Key;
        double FinishAt;
    };
    TMap<FEncounterResource, TArray<FEncounterMeal, TInlineAllocator<4>>> EncounterMeals;
    struct FFoodVisit
    {
        FEncounterResource Resource;
        FEcoFoodVisitKey Key;
        double First = 0.;
        double Last = 0.;
        double Requested = 0.;
        double Paid = 0.;
    };
    TMap<int64, FFoodVisit> ActiveFoodVisits;
    FEcoFoodVisitKey FoodVisitKey(const FEncounterResource& Resource, double Now) const;
    void SampleFoodVisit(int64 AgentId, const FEncounterResource& Resource, double Now, double Paid, double Requested);
    void FinishFoodVisit(int64 AgentId, const FFoodVisit& Visit);
    double FoodVisitFactor(int64 AgentId, const FEncounterResource& Resource, double Now) const;
    TMap<int64, FPendingEncounterThreat> PendingEncounterThreats;
    EEcoEncounterMedium EncounterMedium(const FMassEntityManager& Manager, FMassEntityHandle Entity) const;
    void RecordHuntEncounter(const FMassEntityManager& Manager, int64 HunterId, FName PreySpecies,
        FName Region, double Now, double Yield);
    void ResolveEncounterEvidence(const FMassEntityManager& Manager, double Now);
    const FEncounterMeal* VisibleEncounterCompetitor(const FEncounterResource& Key, int64 AgentId, FName Species,
        const FVector& Position, double Now, const FMassEntityManager& Manager) const;
    void ObserveSharedMeal(const FMassEntityManager& Manager, int64 AgentId, FName Species,
        const FEncounterResource& Key, const FVector& Position, double Now, double Paid, double Requested,
        double StockBefore, double AllocationDemand = 0., bool bFeedingPlaceDenied = false);
    double EncounterFoodFactor(int64 AgentId, const FEncounterResource& Key, const FVector& Destination,
        double Now) const;
    double EncounterPlaceFactor(const FEcoFaunaExperience& Memory, FName Region, EEcoEncounterMedium Medium,
        const FVector& Destination, double Now) const;
    TMap<int64, EcoFaunaSocial::FExchange> FaunaSocialOffers;
    TMap<int64, uint16> FaunaSocialPresentation;
    void ProcessFaunaSocial(FMassEntityManager& Manager, double Now);
    void RankFaunaPartners(int64 Subject, TArrayView<int64> Candidates, double Now) const;
    void ObserveInterruptedForage(int64 AgentId, FName Species, FName Region, const FEcoFaunaFragment& Fauna,
        const FVector& Position, double Now);
    double ExperiencePreference(int64 AgentId, const FEcoExperienceKey& Key, double Now) const;
    double RankFaunaFood(double Score, int64 AgentId, FName Region, double Now,
        EEcoFaunaFoodIntent Kind, int64 TargetAgentId = 0, FName PatchId = NAME_None,
        FName PreySpecies = NAME_None, int32 PatchAccess = 0, bool bViaShore = false,
        EEcoEncounterMedium Medium = EEcoEncounterMedium::Ground) const;
    int32 CountFauna(FName RegionId, FName SpeciesId = NAME_None) const;
    FIntPoint CountFaunaDiets(FName RegionId) const;
    int32 SpawnFauna(FName RegionId, const FEcoFaunaSpecies& Species, const TArray<FVector>& Positions,
        const FEcoServerTimeSnapshot& Time, EcoLifeV3::EOrigin Origin = EcoLifeV3::EOrigin::Initial);
    double FaunaBirthPlantReserve(const FRegionEcologyState& Region, int32 Count) const;
    void MoveFauna(float Delta, double Now);
    void MoveFaunaInWater(FMassEntityManager& Manager, FMassEntityHandle Entity, const FEcoFaunaSpecies& Species,
        float Delta, double Now, double PhysicalCondition, float Darkness, bool bAdaptiveMeal, float ActivityBlend,
        const FVector* NurseryGoal);
    void MoveFaunaWaterCarcass(FMassEntityManager& Manager, FMassEntityHandle Entity, const FEcoFaunaSpecies& Species,
        float Delta, double Now);
    int64 FindFaunaWaterPrey(const FMassEntityManager& Manager, FMassEntityHandle Entity, const FEcoFaunaSpecies& Species,
        const FVector& From, double Now, bool bInWater, double ApproachSeconds, double& BestScore, FVector& Goal,
        double SwimSpeedFromBank = 0.) const;
    void ReconcileFaunaPassages(FMassEntityManager& EM, const FEcoServerTimeSnapshot& Time, double ObservedTime, int64 Step,
        TArray<FEcoMigrationOutcome>& Arrivals);
    void ProcessFaunaPredation(double Now);
    FMassEntityHandle SelectFaunaGuard(const FMassEntityManager& Manager, FMassEntityHandle Child,
        FMassEntityHandle Hunter, double Now, const FEcoFaunaSpecies* ContactHunterProfile = nullptr) const;
    bool CanHuntFauna(const FMassEntityManager& Manager, FMassEntityHandle Predator, FMassEntityHandle Prey,
        const FEcoFaunaSpecies& Profile, double Now, bool bContact, bool bCheckVisibility = true, FName* Rejection = nullptr) const;
    bool MoveFaunaFlight(const FEcoFaunaSpecies& Profile, FName Region, FEcoFaunaFragment& Fauna,
        const FVector& Position, double Now, double Delta, bool bExactLanding, FVector& Destination) const;
    double FaunaCruiseSpeed(const FEcoFaunaSpecies& Profile, const FEcoFaunaFragment& Fauna, double Now) const;
    double FaunaFlightStaminaDrain(const FEcoFaunaSpecies& Profile, const FEcoFaunaFragment& Fauna, double HorizontalSpeed) const;
    void RecordTraitHit(const FMassEntityManager& Manager, FMassEntityHandle Entity,
        const FEcoServerTimeSnapshot& Time, const FEcoCombatDamageOutcome& Outcome) const;
    bool ProcessFauna(const FEcoServerTimeSnapshot& Time);
    TMap<int64, FEcoFaunaCarcass> FaunaCarcasses;
    TMap<FName, EcoTracesV3::FField> FaunaScent;
    TMap<int64, int64> WolfCarrionTargets;
    void CommitFaunaCarcass(const FEcoDeathOutcome& Death, float NativeReserved);
    void FeedWolvesFromCarrion(double Now);
    void FeedNativeWolfYoung(double Now);
    struct FFaunaBirth { FName Region, Species; int64 ParentA = 0, ParentB = 0; double Due = 0.; FName NestId, NurseryId; };
    TArray<FFaunaBirth> FaunaBirths;
    double NextFaunaBirthScan = 0.;
    UPROPERTY(Transient) TObjectPtr<UMassEntityConfigAsset> FaunaConfig;
	bool StartAuthority();
	int32 Spawn(FName RegionId, int32 Count, bool bPredator, const FEcoServerTimeSnapshot& Time,
		const TArray<FVector>* PositionsOverride=nullptr);
    bool ProcessNaturalBirths(const FEcoServerTimeSnapshot& Time);
    void RecordTraitOutcome(const FMassEntityManager& Manager, FMassEntityHandle Entity,
        const FEcoServerTimeSnapshot& Time, const TCHAR* Event, int64 RelatedAgent = 0,
        int32 DeathCause = INDEX_NONE, bool bPlayerHunt = false, FName PreviousRegion = NAME_None) const;
    struct FPendingBirth { int64 ParentA=0,ParentB=0; FName Region; double Due=0; bool bPredator=false; };
    TArray<FPendingBirth> PendingBirths;
    struct FPendingRecovery { FName Region, Species; double Issued = 0.; };
    TArray<FPendingRecovery> PendingRecoveries;
    TMap<FName,double> LastHerbRecovery,LastWolfRecovery;
    TMap<FName, TMap<FName, double>> LastFaunaRecovery;
    bool QueueRecovery(FName RegionId, FName SpeciesId, const TMap<FName, double>* History);
    bool ProcessFaunaRecovery(FName RegionId, const FEcoFaunaSpecies& Species, const FEcoServerTimeSnapshot& Time);
    bool ProcessPopulationRecovery(const FEcoServerTimeSnapshot& Time);
    double NextBirthScan=0;
    struct FPlayerStrike { TWeakObjectPtr<APawn> Player; double Issued=0; };
    TArray<FPlayerStrike> PlayerStrikes;
    TMap<TWeakObjectPtr<APawn>,double> StrikeCooldown;
    uint64 StrikeSequence=0;
    void ProcessPlayerStrikes(const FEcoServerTimeSnapshot& Time);
    struct FDeerFeedInventory
    {
        int32 Rations = 0;
        int64 PendingDeer = 0;
        double NextRequest = 0.;
    };
    struct FDeerFeedReservation
    {
        TWeakObjectPtr<APawn> Player;
        TWeakObjectPtr<AController> Controller;
        FName Region;
        int32 Epoch = 0;
        double IssuedAt = 0.;
        double ExpiresAt = 0.;
        double Energy = 0.;
    };
    TMap<TWeakObjectPtr<AController>, FDeerFeedInventory> DeerFeedInventories;
    TMap<int64, FDeerFeedReservation> PendingDeerFeeds;
    void CancelDeerFeed(int64 DeerId, const TCHAR* Reason);
    void ExpireDeerFeeds(const FEcoServerTimeSnapshot& Time);
    void CancelDeerFeedsForRestore();
    void RecordDeerPlayerExperience(FName Region, double Now, bool bFeeding, double Fraction);
    double CommitNativeCarcass(const FEcoDeathOutcome& Death);
    void UpdateHitProxies();
    void ResetCombat();
    void ProcessCombatDamage(const FEcoServerTimeSnapshot& Time);
    void ProcessComboDamage(const FEcoServerTimeSnapshot& Time, uint64 ThroughSequence=MAX_uint64);
    void ProcessCreaturePlayerAttacks(const FEcoServerTimeSnapshot& Time, uint64 ThroughSequence=MAX_uint64);
    bool GuideRuleFaunaPlayerCombat(int64 Id, FName Region, const FEcoFaunaSpecies& Species, const FEcoFaunaFragment& Fauna,
        const FTransform& Transform, double Now, float Darkness, float Rain, bool bAvailable, FVector& Goal);
    void ApplyPlayerDamage(APawn& Player, FMassEntityHandle Target, float Damage, const FEcoServerTimeSnapshot& Time);
    struct FComboDamage
    {
        TWeakObjectPtr<APawn> Player;
        TWeakObjectPtr<AController> Controller;
        TWeakObjectPtr<UEcoMeleeHitComponent> Source;
        TWeakObjectPtr<class UEcoWeaponFireComponent> WeaponSource;
        int32 Epoch=0, Stage=0;
        uint32 Avatar=0;
        int64 Execution=0, Target=0;
        uint64 Sequence=0;
        double Issued=0, RealIssued=0;
        float Damage=0;
    };
    TArray<FComboDamage> ComboDamage;
    struct FHuntingKill { TWeakObjectPtr<UEcoMeleeHitComponent> Source; FEcoCombatDamageOutcome Outcome; TWeakObjectPtr<class UEcoWeaponFireComponent> WeaponSource; };
    TMap<int64,FHuntingKill> PendingHuntingDeaths;
    TMap<FString,double> ComboReceipts;
    UPROPERTY(Transient) TMap<int64,TObjectPtr<AEcoCreatureHitProxy>> HitProxies;
    UPROPERTY(Transient) TArray<TObjectPtr<AEcoCreatureHitProxy>> HitProxyPool;
    int32 CombatEpoch=0;
    struct FCreaturePlayerCombat
    {
        TWeakObjectPtr<APawn> Target;
        uint32 Avatar=0;
        double Due=-1, Cooldown=0, LastSeen=-1;
        bool bPending=false;
        double ContactTime=0;
        uint64 Sequence=0;
        FName Region;
        bool bStalking=false;
    };
    TMap<int64, FCreaturePlayerCombat> PlayerCombat;
    FEcoCombatDiagnostics CombatDiagnostics;
    uint64 CombatContactSequence=0;
	bool BuildSpawnPositions(const FEcoCreatureSpawnGroup& Group, int32 Count, bool bPredator, TArray<FVector>& Out) const;
	void UpdateHabitatStreaming();
	void Reconcile(float DeltaSeconds);
	bool ProcessResourceStep(const FEcoServerTimeSnapshot& Time, double ObservedTime);
	bool BuildAgentLookup();
	bool ReconcilePopulation();
	void UpdatePresentationAndNoise(float DeltaSeconds);
	void UpdateSensoryPresentation();
	void UpdateSimulationLOD();
	void SyncVisuals(float DeltaSeconds);
#if !UE_BUILD_SHIPPING
	int64 PendingVisibilityTraceId = 0;
#endif
	void PublishSummary();
	void FailRuntime(const TCHAR* Reason);
	TMap<FName,double> NextPresentationAlarm;
	void OnWorldPostActorTick(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	FDelegateHandle PostTickHandle;
	AEcologyRegion* FindRegion(const FVector& Position) const;
	UPROPERTY(Transient) TArray<TObjectPtr<AEcologyRegion>> Regions;
	UPROPERTY(Transient) TArray<TObjectPtr<UMassEntityConfigAsset>> AdditionalClientConfigs;
	TArray<FMassEntityHandle> Owned;
	struct FBinding { TWeakObjectPtr<AEcoCreatureRepresentationActor> Actor; int64 Sequence = 0; uint32 MovementRevision = 0; };
	TMap<int64, FBinding> Visuals;
	UPROPERTY(Transient) TArray<TObjectPtr<AEcoCreatureRepresentationActor>> VisualPool;
	TMap<int64, FMassEntityHandle> AgentLookup;
	bool bReady = false;
	/** Ownership is captured before travel can temporarily change the old world's NetMode. */
	bool bAuthorityWorld = false;
	bool bWaitingForHabitat = false;
	double NextStreamingUpdate = 0;
	double LastResourceTime = 0;
    double FaunaMotionTime = -1.;
    UPROPERTY(Transient) TObjectPtr<UEcoPolicyV3IntegratedStepProcessor> MixedNativeStep;
    UPROPERTY(Transient) TObjectPtr<UEcoPolicyV3IntegratedVisualProcessor> MixedNativeTransforms;
    double AuthorityClockWorldOrigin = 0.;
	double NextLog = 0;
    double NextAuditSample = 0;
	int64 Step = 0;
	int32 SummaryRevision = 0;
	double NextMigrationTime = 0.0;
	FEcoServerTimeSnapshot CompletedTime;
	int64 SuccessfulBirths = 0;
	int64 CommittedDeaths = 0;
	struct FSpeciesTotals { int64 Births = 0, Deaths = 0, Incoming = 0, Outgoing = 0; };
	TMap<FName, TMap<FName, FSpeciesTotals>> SpeciesTotals;
    TMap<int64, FEcoBehaviorReasonHistory> GameplayReasons;
	double TestExitAfter = 0;
	double TestCaptureAt = 0;
	double StartedAt = 0;
#if WITH_DEV_AUTOMATION_TESTS
	void UpdateTestObserver();
	bool bTestObserverCycle = false;
	int32 LastTestObserverPhase = INDEX_NONE;
#endif
};

UCLASS()
class ADAPTIVEECOSYSTEM_API AEcoCreatureIntegrationGameMode : public AAdaptiveEcosystemGameMode
{
	GENERATED_BODY()
public:
	AEcoCreatureIntegrationGameMode();
	virtual void InitGameState() override;
	virtual void PostLogin(APlayerController* NewPlayer) override;
	virtual void Logout(AController* Exiting) override;
};
