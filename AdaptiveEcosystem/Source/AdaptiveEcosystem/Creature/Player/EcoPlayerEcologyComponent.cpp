#include "Creature/Player/EcoPlayerEcologyComponent.h"
#include "AI/Social/Alarm/EcoThreatSourceComponent.h"
#include "AI/Social/Senses/EcoNoiseSubsystem.h"
#include "Creature/Audio/EcoFootstepAudioComponent.h"
#include "Creature/Audio/EcoFootstepAudioSet.h"
#include "Creature/Representation/EcoCreatureVisualState.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Components/CapsuleComponent.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Net/UnrealNetwork.h"
#include "Engine/World.h"
#include "InputCoreTypes.h"
#include "World/EcologyRegion.h"
#include "World/EcologyWorldSubsystem.h"
#include "EngineUtils.h"
#include "Player/EcoPlayerState.h"
#include "Player/EcoWeaponFireComponent.h"
#include "HAL/IConsoleManager.h"
#include "Creature/Runtime/EcoCreatureIntegrationSpawner.h"
static TAutoConsoleVariable<int32> CVarPlayerGaitLog(TEXT("eco.Player.GaitLog"),0,TEXT("Log accepted player gait changes and server movement speed."));
UEcoPlayerEcologyComponent::UEcoPlayerEcologyComponent()
{
    PrimaryComponentTick.bCanEverTick=true;PrimaryComponentTick.TickGroup=TG_PostPhysics;
    SetIsReplicatedByDefault(true);
}
void UEcoPlayerEcologyComponent::BeginPlay()
{
    Super::BeginPlay();OnRep_Gait();
    for (TActorIterator<AEcoCreatureIntegrationSpawner> It(GetWorld()); It; ++It)
        if (auto* Set = It->FootstepAudioSet.Get(); Set && Set->FindProfile(EcoFootsteps::Player))
        {
            AudioSet = Set;
            break;
        }
    if(GetOwner()->HasAuthority()) {
        if (auto* Fire = GetOwner()->FindComponentByClass<UEcoWeaponFireComponent>())
        {
            ShotSource = Fire;
            Fire->OnShot.AddUniqueDynamic(this, &UEcoPlayerEcologyComponent::ObserveConfirmedShot);
        }
        ThreatSource=NewObject<UEcoThreatSourceComponent>(GetOwner());
        GetOwner()->AddInstanceComponent(ThreatSource);ThreatSource->bThreatEnabled=bThreatEnabled;ThreatSource->RegisterComponent();
    }
    if(GetNetMode()!=NM_DedicatedServer) {
        LocalAudio=NewObject<UEcoFootstepAudioComponent>(GetOwner());
        GetOwner()->AddInstanceComponent(LocalAudio);LocalAudio->AudioSet=AudioSet;LocalAudio->RegisterComponent();
    }
}
void UEcoPlayerEcologyComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (auto* Fire = ShotSource.Get())
        Fire->OnShot.RemoveDynamic(this, &UEcoPlayerEcologyComponent::ObserveConfirmedShot);
    Super::EndPlay(EndPlayReason);
}

void UEcoPlayerEcologyComponent::ObserveConfirmedShot(int64 Execution, FVector Muzzle, FVector)
{
    const auto* Fire = ShotSource.Get();
    // ServerFire broadcasts synchronously while its authoritative shot scope is open.
    if (!GetOwner()->HasAuthority() || !bThreatEnabled || !Fire || !Fire->HasAuthoritativeShot()
        || Execution != Fire->GetExecution() || Execution <= LastShotExecution || ShotNoiseRange <= 0.f) return;
    LastShotExecution = Execution;
    if (auto* Noise = GetWorld()->GetSubsystem<UEcoNoiseSubsystem>())
        Noise->ReportNoise(Muzzle, 1.f, ShotNoiseRange, 1.f, GetOwner(), TEXT("Player.Shot"));
}
void UEcoPlayerEcologyComponent::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{Super::GetLifetimeReplicatedProps(OutLifetimeProps);DOREPLIFETIME(UEcoPlayerEcologyComponent,Gait);}
void UEcoPlayerEcologyComponent::OnRep_Gait()
{
    if(auto* C=Cast<ACharacter>(GetOwner())) C->GetCharacterMovement()->MaxWalkSpeed=
        Gait==EEcoPlayerGait::Sneak?SneakSpeed:Gait==EEcoPlayerGait::Run?RunSpeed:WalkSpeed;
}
void UEcoPlayerEcologyComponent::SetGait(EEcoPlayerGait NewGait)
{
    if (uint8(NewGait)>uint8(EEcoPlayerGait::Run)) return;
    bHasExplicitGaitInput=true;
    ApplyLocalGait(NewGait);
}
void UEcoPlayerEcologyComponent::ApplyLocalGait(EEcoPlayerGait NewGait)
{
    if(CVarPlayerGaitLog.GetValueOnGameThread()&&NewGait!=Gait)UE_LOG(LogTemp,Log,TEXT("[Eco Player Gait Request] Owner=%s New=%d Current=%d"),*GetNameSafe(GetOwner()),uint8(NewGait),uint8(Gait));
    if(NewGait==Gait)return;
    Gait=NewGait;OnRep_Gait();
    if(CVarPlayerGaitLog.GetValueOnGameThread())UE_LOG(LogTemp,Log,TEXT("[Eco Player Gait] Owner=%s Authority=%d Gait=%d"),*GetNameSafe(GetOwner()),GetOwner()->HasAuthority(),uint8(Gait));
    if(!GetOwner()->HasAuthority())ServerSetGait(NewGait);
}
void UEcoPlayerEcologyComponent::ServerSetGait_Implementation(EEcoPlayerGait NewGait)
{if(uint8(NewGait)<=uint8(EEcoPlayerGait::Run)){Gait=NewGait;OnRep_Gait();}}
void UEcoPlayerEcologyComponent::TryStrike()
{if(GetOwner()->HasAuthority())ServerTryStrike_Implementation();else ServerTryStrike();}
void UEcoPlayerEcologyComponent::ServerTryStrike_Implementation()
{if(auto* P=Cast<APawn>(GetOwner());P&&P->HasAuthority()&&P->IsPlayerControlled()&&!P->GetPlayerState<AEcoPlayerState>())
    for(TActorIterator<AEcoCreatureIntegrationSpawner> It(GetWorld());It;++It){It->QueuePlayerStrike(*P);break;}}
void UEcoPlayerEcologyComponent::TryFeedDeer()
{
    const auto* Pawn = Cast<APawn>(GetOwner());
    if (!Pawn || !Pawn->IsLocallyControlled() || NextFeedRequest == MAX_int64) return;
    const int64 RequestId = ++NextFeedRequest;
    if (Pawn->HasAuthority()) ServerTryFeedDeer_Implementation(RequestId);
    else ServerTryFeedDeer(RequestId);
}

void UEcoPlayerEcologyComponent::ServerTryFeedDeer_Implementation(int64 RequestId)
{
    auto* Pawn = Cast<APawn>(GetOwner());
    if (!Pawn || !Pawn->HasAuthority() || !Pawn->IsPlayerControlled() || RequestId <= LastFeedRequest) return;
    LastFeedRequest = RequestId;
    for (TActorIterator<AEcoCreatureIntegrationSpawner> It(GetWorld()); It; ++It)
    {
        if (!It->UsesDeerPlayerExperience()) continue;
        It->QueueDeerFeed(*Pawn);
        break;
    }
}
void UEcoPlayerEcologyComponent::TickComponent(float Dt,ELevelTick Type,FActorComponentTickFunction* Function)
{
    Super::TickComponent(Dt,Type,Function);
    auto* Pawn = Cast<ACharacter>(GetOwner());
    if (!Pawn) return;
    const auto* PlayerState = Pawn->GetPlayerState();
    // Controllers are private to their owning peer. Simulated player pawns still have replicated PlayerState.
    const bool bRemotePlayer = Pawn->GetNetMode() == NM_Client && PlayerState && !PlayerState->IsABot();
    if (!Pawn->IsPlayerControlled() && !bRemotePlayer) return;
    if(Pawn->IsLocallyControlled())if(auto* PC=Cast<APlayerController>(Pawn->GetController())){
        const bool Pressed=PC->IsInputKeyDown(EKeys::F);
        if(Pressed&&!bStrikeHeld&&!Pawn->GetPlayerState<AEcoPlayerState>())for(TActorIterator<AEcoCreatureIntegrationSpawner> It(GetWorld());It;++It)
            if(It->bEnableEcosystemLife){TryStrike();break;}
        bStrikeHeld=Pressed;
#if !UE_BUILD_SHIPPING
        const bool FeedPressed = PC->IsInputKeyDown(EKeys::H);
        if (FeedPressed && !bFeedHeld) TryFeedDeer();
        bFeedHeld = FeedPressed;
#endif
    }
    if(bUseKeyboardGait&&!bHasExplicitGaitInput&&Pawn->IsLocallyControlled())
        if(auto* PC=Cast<APlayerController>(Pawn->GetController()))
            ApplyLocalGait(PC->IsInputKeyDown(EKeys::LeftControl)?EEcoPlayerGait::Sneak:PC->IsInputKeyDown(EKeys::LeftShift)?EEcoPlayerGait::Run:EEcoPlayerGait::Walk);
    const auto* Health=Pawn->GetPlayerState<AEcoPlayerState>();
    const bool Alive=!Health||Health->IsAlive();
    if(ThreatSource)ThreatSource->bThreatEnabled=bThreatEnabled&&Alive;
    if(!Alive){ServerCadence.Reset();if(LocalAudio)LocalAudio->ResetCadence();return;}
    const float Speed=Pawn->GetVelocity().Size2D();
    const FVector Pos=Pawn->GetActorLocation()-FVector(0,0,Pawn->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
    const bool Grounded=Pawn->GetCharacterMovement()->IsMovingOnGround();
    const auto* Profile = AudioSet ? AudioSet->FindProfile(EcoFootsteps::Player) : nullptr;
    const float Gain = Gait == EEcoPlayerGait::Sneak ? .26f : Gait == EEcoPlayerGait::Run ? 1.f : .85f;
    FName Region;
    if (Profile || LocalAudio)
        if (const auto* Geography=GetWorld()->GetSubsystem<UEcologyWorldSubsystem>())
            if (const auto* Found=Geography->FindRegionAtPosition(Pos)) Region=Found->RegionId;
    if(Pawn->HasAuthority()) {
        if(ThreatSource)ThreatSource->bThreatEnabled=bThreatEnabled;
        const float Spacing = Profile ? AudioSet->Evaluate(*Profile, EEcoFootstepSurface::Dry, Speed, 1.f, Gain).Spacing
            : Gait==EEcoPlayerGait::Run?220.f:140.f;
        if(ServerCadence.Advance(Pos,Speed,Grounded,Dt,Spacing,40.f))
            if(auto* Noise=GetWorld()->GetSubsystem<UEcoNoiseSubsystem>())
            {
                if (Profile)
                {
                    FEcoFootstepContact Contact;
                    if (AudioSet->ResolveContact(*GetWorld(), Pos, Region, Pawn, Contact))
                    {
                        const auto Levels = AudioSet->Evaluate(*Profile, Contact.Surface, Speed, 1.f, Gain);
                    Noise->ReportPlayerFootstep(Contact.Position, Levels.Loudness, Levels.NoiseRange, Profile->Threat, *Pawn,
                        Gait == EEcoPlayerGait::Walk ? EcoNoise::EGait::Walk : Gait == EEcoPlayerGait::Run ? EcoNoise::EGait::Run : EcoNoise::EGait::Sneak);
                    }
                }
            else Noise->ReportPlayerFootstep(Pos,Gait==EEcoPlayerGait::Sneak?.12f:Gait==EEcoPlayerGait::Run?1.f:.4f,2000.f,1.f,*Pawn,
                Gait == EEcoPlayerGait::Walk ? EcoNoise::EGait::Walk : Gait == EEcoPlayerGait::Run ? EcoNoise::EGait::Run : EcoNoise::EGait::Sneak);
            }
    }
    if(LocalAudio) {
        FEcoCreatureVisualState S;S.bAlive=Grounded;S.Position=Pos;S.Velocity=Pawn->GetVelocity();S.WorldTime=GetWorld()->GetTimeSeconds();
        S.RegionId=Region;S.SpeciesId=EcoFootsteps::Player;
        LocalAudio->Consume(S,Dt,false,Gain,Gait==EEcoPlayerGait::Run);
    }
}
