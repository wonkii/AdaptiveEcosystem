#include "World/EcoWorldClockSubsystem.h"
#include "World/EcoDayCycleProvider.h"
#include "AdaptiveEcosystem.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include <cmath>

bool EcoClock::EvaluateFixedCycle(double Time, double DaySeconds, double NightSeconds, FEcoDayCycleState& Out)
{
	const double Duration = DaySeconds + NightSeconds;
	if (!FMath::IsFinite(Time) || Time < 0.0 || !FMath::IsFinite(Duration)
		|| !FMath::IsFinite(DaySeconds) || !FMath::IsFinite(NightSeconds)
		|| DaySeconds <= 0.0 || NightSeconds <= 0.0 || Time / Duration >= static_cast<double>(MAX_int64))
	{
		return false;
	}
	Out.CycleId = static_cast<int64>(FMath::FloorToDouble(Time / Duration));
	const double CycleStart = static_cast<double>(Out.CycleId) * Duration;
	const bool bDay = Time < CycleStart + DaySeconds;
	Out.Phase = bDay ? EEcoDayPhase::Day : EEcoDayPhase::Night;
	Out.PhaseStartSeconds = bDay ? CycleStart : CycleStart + DaySeconds;
	Out.PhaseEndSeconds = bDay ? CycleStart + DaySeconds : CycleStart + Duration;
	return IsValidPhase(Time, Out);
}

bool EcoClock::IsValidPhase(double Time, const FEcoDayCycleState& Phase)
{
	return FMath::IsFinite(Time) && Time >= 0.0 && Phase.CycleId >= 0
		&& (Phase.Phase == EEcoDayPhase::Day || Phase.Phase == EEcoDayPhase::Night)
		&& FMath::IsFinite(Phase.PhaseStartSeconds) && FMath::IsFinite(Phase.PhaseEndSeconds)
		&& Phase.PhaseStartSeconds >= 0.0 && Phase.PhaseStartSeconds <= Time && Time < Phase.PhaseEndSeconds;
}

double EcoClock::Darkness(const FEcoServerTimeSnapshot& Time)
{
	const auto& Phase = Time.DayCycle;
	const double Duration = Phase.PhaseEndSeconds - Phase.PhaseStartSeconds;
	if (Time.WorldEpoch <= 0 || !FMath::IsFinite(Time.ServerTimeSeconds) || Duration <= 0
		|| Time.ServerTimeSeconds < Phase.PhaseStartSeconds || Time.ServerTimeSeconds > Phase.PhaseEndSeconds
		|| (Phase.Phase != EEcoDayPhase::Day && Phase.Phase != EEcoDayPhase::Night)) return -1;
	const double Edge = FMath::Min(Time.ServerTimeSeconds - Phase.PhaseStartSeconds, Phase.PhaseEndSeconds - Time.ServerTimeSeconds);
	return FMath::Clamp(.5 + (Phase.Phase == EEcoDayPhase::Night ? 1. : -1.) * Edge / (Duration * .2), 0., 1.);
}

bool UEcoWorldClockSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return Super::ShouldCreateSubsystem(Outer) && World && World->IsGameWorld() && World->GetNetMode() != NM_Client;
}

bool UEcoWorldClockSubsystem::HasServerAuthority() const
{
	return IsInGameThread() && GetWorld() && GetWorld()->IsGameWorld() && GetWorld()->GetNetMode() != NM_Client;
}

bool UEcoWorldClockSubsystem::SetDayCycleProvider(UObject* Provider)
{
	if (!HasServerAuthority() || bRunning || !IsValid(Provider) || Provider->GetWorld() != GetWorld()
		|| !Cast<IEcoDayCycleProvider>(Provider))
	{
		return false;
	}
	DayCycleProvider = Provider;
	return true;
}

bool UEcoWorldClockSubsystem::StartClock(int32 WorldEpoch, double DaySeconds, double NightSeconds)
{
	if (!HasServerAuthority() || WorldEpoch <= 0) return false;
	if (bRunning) return Current.WorldEpoch == WorldEpoch;
	FEcoDayCycleState Check;
	if (!EcoClock::EvaluateFixedCycle(0.0, DaySeconds, NightSeconds, Check)) return false;
	DayDuration = DaySeconds;
	NightDuration = NightSeconds;
	Current.WorldEpoch = WorldEpoch;
	FEcoServerTimeSnapshot Initial;
	if (!GetSnapshotAt(0.0, Initial)) return false;
	Current = Initial;
	bRunning = true;
	return true;
}

bool UEcoWorldClockSubsystem::GetSnapshotAt(double TimeSeconds, FEcoServerTimeSnapshot& Out) const
{
	if (!HasServerAuthority() || !FMath::IsFinite(TimeSeconds) || TimeSeconds < 0.0) return false;
	FEcoDayCycleState Phase;
	if (DayCycleProvider)
	{
		const IEcoDayCycleProvider* Provider = Cast<IEcoDayCycleProvider>(DayCycleProvider);
		if (!Provider || !Provider->EvaluateDayCycle(TimeSeconds, Phase)) return false;
	}
	else if (!EcoClock::EvaluateFixedCycle(TimeSeconds, DayDuration, NightDuration, Phase)) return false;
	if (!EcoClock::IsValidPhase(TimeSeconds, Phase)) return false;
	Out.WorldEpoch = Current.WorldEpoch;
	Out.ServerTimeSeconds = TimeSeconds;
	Out.DayCycle = Phase;
	return true;
}

bool UEcoWorldClockSubsystem::GetEcologyDaysAt(double TimeSeconds, int32& OutEpoch, double& OutDays) const
{
	FEcoServerTimeSnapshot Sample;
	if (!bRunning || !GetSnapshotAt(TimeSeconds, Sample)) return false;
	const FEcoDayCycleState& Phase = Sample.DayCycle;
	double Start = Phase.PhaseStartSeconds;
	double End = Phase.PhaseEndSeconds;
	if (DayCycleProvider)
	{
		const bool bDay = Phase.Phase == EEcoDayPhase::Day;
		const double AdjacentTime = bDay ? End : std::nextafter(Start, 0.0);
		FEcoServerTimeSnapshot Adjacent;
		if (!GetSnapshotAt(AdjacentTime, Adjacent) || Adjacent.DayCycle.CycleId != Phase.CycleId
			|| Adjacent.DayCycle.Phase == Phase.Phase) return false;
		if (bDay) End = Adjacent.DayCycle.PhaseEndSeconds;
		else Start = Adjacent.DayCycle.PhaseStartSeconds;
	}
	else
	{
		Start = static_cast<double>(Phase.CycleId) * (DayDuration + NightDuration);
		End = Start + DayDuration + NightDuration;
	}
	if (!(End > Start) || TimeSeconds < Start || TimeSeconds >= End) return false;
	OutEpoch = Sample.WorldEpoch;
	OutDays = static_cast<double>(Phase.CycleId) + (TimeSeconds - Start) / (End - Start);
	return FMath::IsFinite(OutDays);
}

bool UEcoWorldClockSubsystem::AdvanceClock(double DeltaSeconds)
{
	if (!HasServerAuthority() || !bRunning || !FMath::IsFinite(DeltaSeconds) || DeltaSeconds < 0.0) return false;
	FEcoServerTimeSnapshot Next;
	if (!GetSnapshotAt(Current.ServerTimeSeconds + DeltaSeconds, Next)
		|| Next.DayCycle.CycleId < Current.DayCycle.CycleId
		|| (Next.DayCycle.CycleId == Current.DayCycle.CycleId
			&& Next.DayCycle.PhaseStartSeconds < Current.DayCycle.PhaseStartSeconds)) return false;
	Current = Next;
	return true;
}

void UEcoWorldClockSubsystem::PrintServerTime(bool bPrintToScreen) const
{
	if (!HasServerAuthority() || !bRunning) return;
	const FString Message = FString::Printf(TEXT("[Eco Server Time][%s] Epoch=%d Time=%.2fs Cycle=%lld %s Remaining=%.2fs"),
		*GetWorld()->GetName(), Current.WorldEpoch, Current.ServerTimeSeconds, Current.DayCycle.CycleId,
		Current.DayCycle.Phase == EEcoDayPhase::Day ? TEXT("Day") : TEXT("Night"),
		Current.DayCycle.PhaseEndSeconds - Current.ServerTimeSeconds);
	UE_LOG(LogAdaptiveEcosystem, Log, TEXT("%s"), *Message);
	if (bPrintToScreen && GEngine && GetWorld()->GetNetMode() != NM_DedicatedServer)
	{
		GEngine->AddOnScreenDebugMessage(static_cast<uint64>(GetUniqueID()), 2.0f, FColor::Cyan, Message);
	}
}

void UEcoWorldClockSubsystem::Deinitialize()
{
	bRunning = false;
	DayCycleProvider = nullptr;
	Current = FEcoServerTimeSnapshot();
	Super::Deinitialize();
}
