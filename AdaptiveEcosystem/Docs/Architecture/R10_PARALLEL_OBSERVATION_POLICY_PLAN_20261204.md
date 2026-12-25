# R10 개체별 관측·정책 추론 병렬화 개발 명세

**승인 대기 · 2026-12-04 · 대상 브랜치 `jwj_1202`, HEAD `5e26c4d4`와 로컬 R10 이웃 격자 변경 기준**

승인 요청 사항은 **R10 데모에서 한 결정의 관측 행과 행동 행을 두 번의 동기식 범위 작업으로 계산**하는 것이다. 세계 상태의 소유자는 계속 R10의 `FWorld`다. 첫 구현은 직렬 모드를 기본으로 제공하고, 아래 동등성·성능 기준을 통과한 규모에서 자동 선택을 적용한다. Mass 전환은 이 승인의 범위 밖이다.

루트 AGENTS.md에서 확인한 절차는 공통 맥락 확인, 현재 Source·담당 계약 대조, 문서 링크·diff 검증, C++ 변경 후 직접 UBT 빌드다. 확인한 파일에는 별도 PLAN 절이 없어 이번 요청의 서브에이전트 조사 → 대안 평가 → 명세 → 사용자 승인 순서를 적용했다. 독립 검토 세 건은 각각 R10 데이터 경쟁과 결정성, V1·v3 재사용과 복잡도, 설치 UE 5.8 및 Epic 공식 병렬 API를 조사했다. 아래 함수와 성능 기준은 제안이며 현재 동작과 실측값은 별도로 표기한다.

## 1. 현재 구현과 보존할 동작

| 경계 | 현재 사실 | 개발 계약 |
|---|---|---|
| 결정 시작·종료 | 게임 스레드의 StepSim이 이전 위치를 보관하고 Observe → DecideActions → Step을 호출한다. Tick은 한 프레임에 여러 결정을 따라잡을 수 있다. | 같은 결정이 끝나기 전에 다음 결정·두뇌 교체·월드 정리·Actor 동기화를 시작하지 않는다. 출력 완성 후 기존 Step을 정확히 한 번 호출한다. |
| 관측 | 슬롯별 셀·높이·유효 시야·수면 인접·숨김을 준비한다. XY 격자를 한 번 구축하고 원래 슬롯 순서로 후보를 검사한다. 살아 있는 개체는 206개 float를 쓰며 죽은 슬롯은 0이다. | 기존 종별 관측 마스크, 차폐와 시야, 먹이·사체·수중/공중 판정과 동족 합산 순서를 보존한다. 보이는 개체 전체로 동족 통계를 구하고, 거리·슬롯 번호로 정렬한 상위 8마리만 이웃 관측에 쓴다. |
| 행동 | 종별 상수 가중치 → BrainLogits → MaskFromObs → SampleFromLogits. 뽑기는 HashUnit(seed, uid, decision)을 사용한다. 두뇌 없는 종은 RuleDecide, 죽은 슬롯은 ActWatch다. | 각 뉴런의 곱셈·합산·tanh 순서와 샘플링의 누적합을 유지한다. 슬롯 재사용 시 현재 UID를 쓴다. 모델 파일·schema·행동 의미·세계 RNG 소비 순서는 기존 계약을 따른다. |
| 월드·팀 기능 | Step은 결정당 두 번 이동·접촉·섭식·대사·생애·사망·재생 등을 실행한다. 접촉은 공유 RNG와 다른 슬롯에 의존한다. 데모는 Dedicated Server와 Client 실행을 거부한다. | 병렬화 범위는 Observe·DecideActions의 행 계산이다. V1/R7e·Social·StateTree·Replication·맵·기존 NetMode·표현·모델 로더의 소유권을 유지한다. |

근거 파일은 [R10 월드와 추론](../../Source/AdaptiveEcosystem/AI/Policy/R10/EcoR10Core.h), [데모 Tick과 StepSim](../../Source/AdaptiveEcosystem/AI/Policy/R10/EcoR10DemoSubsystem.cpp), [기존 격자](../../Source/AdaptiveEcosystem/AI/Policy/EcoSpatialIndexV3.h), [현재 동등성 벤치마크](../../Tools/EcoSpatialBenchmark/R10Neighbors.cpp)다.

## 2. 실행 대안과 Mass Processor의 적용 조건

| 대안 | 장점 | 비용·판정 |
|---|---|---|
| **연속 슬롯 범위 + UE ParallelFor 두 단계** | 기존 슬롯을 그대로 인덱싱하고, 한 코어 수치 커널을 직렬·병렬에서 사용한다. 동기 반환이 입력 수명과 Step 순서를 보장한다. | 범위 분할·두 번의 스케줄 비용이 있다. 작은 개체군은 직렬 선택. 1차 구현으로 채택한다. |
| 범위 안에서 관측 직후 같은 행 추론 | 독립 행끼리 합쳐 장벽 하나와 관측 재읽기를 줄일 수 있다. | 두 단계 독립 계측과 모드별 결함 격리가 어려워진다. 2회 dispatch 비용이 병목으로 측정될 때 기존 기준 경로와 비교한다. |
| 감각 종류별 task 및 종별 행 재정렬 | 특정 감각이나 같은 가중치의 캐시 활용에 유리할 수 있다. | 행 내부 결과 조립·추가 임시 버퍼·불균형·scatter가 필요하다. 현재 슬롯별 작업만으로 독립성이 충분하다. |
| Mass Processor 간 실행 및 청크 내부 병렬 | 실제 Mass Entity가 소유한 fragment에 요구 사항과 실행 순서를 선언할 수 있다. | 현재 R10에는 질의할 R10 Mass 청크가 없다. FWorld와 Entity 사이 복사·동기화·수명 관리 비용이 추가된다. 이번에는 UE 작업 스케줄러만 사용한다. |

**Mass로 연결할 경우의 설계 조건.** Processor 간 동시 실행은 서로의 읽기·쓰기 요구 사항 및 순서 제약을 만족하는 경우에 가능하다. 관측 생산자와 그 결과를 읽는 추론 소비자는 선후 의존성이 있다. 반면 한 Processor의 서로 다른 청크는 같은 읽기 전용 세계 스냅숏과 개체별 출력 fragment를 사용하면 병렬 처리할 수 있다. 청크 내부 순번은 R10의 영속 UID나 슬롯 번호가 아니다. 향후 어댑터에는 슬롯·UID·결정 세대를 대조하는 매핑, 관측과 행동에 대한 per-entity 쓰기 요구, Step 전 완료 장벽이 필요하다. Mass 스케줄러가 외부 std 배열의 쓰기 충돌을 추론한다고 가정하면 안 된다. 전역 FWorld는 단일 소유자가 갱신하고 워커는 동결된 뷰만 읽는다.

UE 5.8의 `FMassEntityQuery::ParallelForEachEntityChunk(Context, ExecuteFunction, Flags)`는 조건에 따라 직렬 실행으로 돌아간다. 설치 엔진의 `MassEntityQuery.cpp`에서 그룹 질의·쿼리 병렬 설정에 따른 fallback을 확인했다. GameThreadOnly subsystem 요구, UObject 접근, 구조 변경·명령 버퍼는 각각 검토해야 한다. 청크 안에 다시 ParallelFor를 중첩하지 않는다. 프로젝트의 `mass.UseProcessingQueue=0`은 기존 복제 질의 호환 설정이므로 이 계획에서 변경할 이유가 없다. [프로젝트 설정](../../Config/DefaultEngine.ini) · [Epic ParallelFor](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Core/ParallelFor?application_version=5.8) · [Epic Mass 청크 실행](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/MassEntity/FMassEntityQuery/ParallelForEachEntityChunk?application_version=5.8) · [Epic Mass 질의와 접근 요구](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/MassEntity/FMassEntityQuery?application_version=5.8)

**프로젝트 내 재사용.** V1의 gather → 수치 배치 → 결과 반영 패턴과 계측 방식을 참고한다. V1의 7/4 규격, due 판정, 64개 추론 기준과 Mass 엔티티 핸들 매핑은 R10 정책과 별개다. R7e에서 가져온 FGrid의 후보 정렬·밀집 fallback과 R10의 실수 연산 커널은 유지한다. 엔진 비의존 헤더를 사용하는 기존 네이티브 도구는 UE 링크 없이 계속 빌드할 수 있어야 한다. [V1 Processor](../../Source/AdaptiveEcosystem/AI/Policy/EcoPolicyProcessor.cpp) · [V1 배치](../../Source/AdaptiveEcosystem/AI/Policy/EcoPolicyBatch.cpp)

## 3. 자료구조, 소유권과 비용

| 데이터 | 자료구조와 수명 | 선택 이유 |
|---|---|---|
| 월드·가중치 | 기존 슬롯별 SoA와 종별 const FBrain 포인터를 결정 동안 대여. 전처리가 만든 셀·높이·유효 시야·수면·숨김 배열과 격자는 join까지 읽기 전용 | 지형·먹이·모델 전체 복사를 피한다. const 메서드라도 Map()은 mutable 먹이 캐시를 갱신하므로 워커에서 호출하지 않는다. |
| 출력 | 연속 float 배열 N×206과 int 배열 N. 실행 전 크기·초깃값 확정. 행 i의 단독 writer가 Obs[206i..206i+206) 또는 Actions[i]를 소유 | 별도 락·맵 조회·결과 재정렬이 필요 없다. 연속 범위는 캐시 지역성을 얻고 false sharing 경계를 범위 끝으로 제한한다. |
| 관측 임시값 | **논리 범위 ID별** candidates, visList, double 관측 임시 행, 선택적 계측값. FRows는 해당 candidates를 빌린 뷰 | 현재 함수 바깥 반복에 선언된 버퍼를 워커끼리 공유하면 경쟁이 발생한다. 한 슬롯의 질의를 끝낸 뒤 같은 버퍼를 다음 슬롯에 재사용한다. |
| 추론 임시값 | 범위별 logits[24], mask[24], h1/h2 float 벡터. 승인된 모델들의 실제 은닉 폭에 맞춰 용량 확보 | 개체별 두 임시 벡터 할당을 줄이고 가중치 읽기와 기존 float 누산을 유지한다. 작업자 스레드 ID 또는 슬롯마다 최대 크기 버퍼를 배정하지 않는다. |
| 스케줄 | N 슬롯을 겹치지 않는 B개 연속 범위로 균등 분할. B는 작업자 예산과 측정한 block 크기로 제한 | 사체·이웃 밀도와 learned/rule 비율에 따라 비용이 다르므로 B와 실제 작업자 수 P를 구분한다. 단계별로 다른 B·직렬 임계값을 허용한다. |

**복잡도.** N은 전체 슬롯, L은 살아 있는 슬롯, C는 순회할 사체 슬롯 수다. 개체 i의 방문 격자 셀·후보·가시 이웃 수를 각각 Gᵢ, Kᵢ, Vᵢ라 하자. 격자 구축은 해시 평균 O(N), 준비·출력 초기화는 O(N×206)이다. 관측 행은 고정 방향 광선·먹이 표본 비용에 사체 순회 O(C), 격자 조회 평균 O(Gᵢ + Kᵢ log(Kᵢ+1)), 가시 판정 및 정렬 O(Kᵢ + Vᵢ log(Vᵢ+1))가 더해진다. 밀집 시 기존 전체 순회로 돌아가므로 관측 최악은 O(N×206 + L×(C + N log(N+1)))이다. 동일 거리에서는 슬롯 번호가 순서를 정한다. 현 단계에서 동족 합산까지 상위 8마리로 자르는 최적화는 관측을 바꾼다.

학습 모델 한 행의 계산량은 O(206H₁ + H₁H₂ + 24H₂ + 24)이며 전체 비용은 실제 종별 은닉 폭으로 합한다. 규칙 모델은 고정 규격 관측을 처리한다. 병렬화해도 총 계산량의 차수는 유지된다. 실제 경과 시간은 직렬 준비·격자 구축 + 단계별 가장 늦은 작업자 시간 + dispatch·join 비용이다. 전체 Step 시간에는 이동·접촉 등 직렬 비용도 남는다. 메모리는 기존 월드·가중치를 제외하고 O(N×206 + N + B×(N + H₁max + H₂max + 206 + 24))가 보수적 상한이다. 밀집 지역의 visList 크기가 N까지 커질 수 있으므로 B를 제한하고 실제 최고 용량을 계측한다. 후보 버퍼 일괄 reserve(N)와 상위 8개 힙 도입은 첫 구현에서 제외한다.

## 4. 실행 구조와 제안 인터페이스

```mermaid
flowchart TD
  T[게임 스레드 · 결정 시작 / 이전 표현 위치 보관] --> F[출력 초기화 · 파생 배열 및 격자 완성]
  F --> O1[관측 범위 0]
  F --> O2[관측 범위 1 … B-1]
  O1 --> J[관측 완료]
  O2 --> J
  J --> I1[추론 범위 0]
  J --> I2[추론 범위 1 … B-1]
  I1 --> K[행동 완료]
  I2 --> K
  K --> S[게임 스레드 · FWorld::Step 1회]
  S --> E[기존 이벤트 처리 및 Tick 표현 동기화]
```

다음은 승인 후 적용할 **제안 선언**이다. 코어 쪽 선언은 표준 C++만 사용한다. 기존 Observe·DecideActions·BrainLogits 호출 형식은 호환 래퍼로 유지한다. FObservationFrame은 현재 결정에서만 유효한 파생 배열·격자와 전역 관측 상수를 담는다.

```cpp
struct FSlotRange { int Begin, End; };  // [Begin, End)
void PrepareObservationFrame(const FWorld& world, bool useGrid, FObservationFrame& frame);
void ObserveRange(const FWorld& world, const FObservationFrame& frame, FSlotRange range,
                  FObserveScratch& scratch, float* observationRows);
void BrainLogitsWithScratch(const FBrain& brain, const float* row,
                            FInferenceScratch& scratch, float* logits);
void DecideRange(const FWorld& world, const std::vector<const FBrain*>& brains,
                 const float* observationRows, uint64_t seed, int64_t decision,
                 FSlotRange range, FInferenceScratch& scratch, int* actions);
// UE 어댑터. callback은 반환 전에 모든 range에 대해 종료한다.
void RunSlotRanges(const TCHAR* label, int32 rangeCount, bool parallel,
                   TFunctionRef<void(int32)> runRange);
```

```text
StepSim의 기존 이전 위치 기록 직후:
  N ← World.NumSlots(); Obs를 N×206개의 0, Actions를 N개의 ActWatch로 준비
  현재 모델 포인터, seed, decision 번호와 실행 설정을 고정
  PrepareObservationFrame(World, 현재 격자 모드, Frame)
  각 단계의 범위 r은 [floor(r*N/B), floor((r+1)*N/B)); 중간 곱은 64비트
  RunSlotRanges("R10.Observe", Bobs, 관측 모드):
    각 살아 있는 슬롯 i의 기존 관측 공식을 원래 순서로 실행
    작업 전용 candidates와 visList를 사용하고 Obs의 i번째 행만 기록
  관측 join 후 계측은 범위 ID 순으로 합산
  RunSlotRanges("R10.Decide", Bdec, 추론 모드):
    학습종은 기존 MLP → mask → HashUnit 표본, 누락 종은 RuleDecide
    작업 전용 scratch를 사용하고 Actions[i]에 기록
  추론 join 후 World.Step(Actions.data()); 기존 이벤트 처리로 복귀
```

N=0이면 작업 생성 없이 빈 출력을 제공한다. B=1 혹은 직렬 설정이면 같은 커널을 호출자에서 실행한다. 병렬은 이름 있는 UE 5.8 ParallelFor(label, B, 1, body, EParallelForFlags::None)를 사용한다. 여기서 1은 이미 나눈 **범위 한 개**를 뜻한다. 작업 내부에서 새 병렬 작업, UObject·Actor·World 쿼리, 벡터 resize·push_back을 공유 출력에 수행하지 않는다. 워커 계측은 범위별 수치로 분리한다. 개별 CPU 시간의 합과 양쪽 장벽을 포함한 벽시계 시간은 다른 지표다.

## 5. 구현 순서와 승인 후 합격 기준

1. **기준선 확보.** 변경 전 전체 탐색·격자 직렬의 관측 원시 바이트, 행동, 모델 ID, seed, 결정 번호와 주요 월드 상태를 저장한다. 추출 전 결과와 비교해 직렬·병렬이 동일한 새 버그를 공유하는 경우도 검출한다. 기존 벤치마크의 32/128/512/1024 슬롯, 실제 16종 두뇌, seed 12345, 22결정 조건을 유지한다.
2. **직렬 커널 추출.** 기존 호출자와 네이티브 도구의 API를 유지하면서 준비 → 관측 범위 → 추론 범위로 분리한다. 한 범위에서 기존 serial reference와 일치해야 다음 단계로 진행한다. 기존 R10 코어의 헤더에 UE 종속성을 추가하지 않는다.
3. **관측만 병렬화.** UE 데모에 단계별 선택을 추가한다. 직렬 추론을 고정하고 범위 수 1·2·다수, 균등 분할의 나머지, 반복 스케줄 변동을 시험한다. 기존 FMeasure에 동시에 더하지 않는다. 프로파일 비활성 시 계측을 위한 슬롯별 락을 만들지 않는다.
4. **추론 병렬화.** 먼저 직렬 관측과 결합하고 마지막에 두 단계를 함께 켠다. 기존 MaskFromObs·SampleFromLogits·RuleDecide와 모델별 가중치를 그대로 호출한다. 결정 사이의 모델 포인터 갱신은 모든 작업이 종료된 후에만 허용한다.
5. **기능 회귀 판정.** 기존 전체 직렬 / 격자 직렬 / 관측만 병렬 / 추론만 병렬 / 둘 다 병렬을 같은 초기 조건으로 실행한다. 63·64·65 슬롯, 희소·밀집, 거리 동점, 가시 이웃 9개 이상, 숨김·차폐·수면 경계, 죽은 슬롯·리스폰 UID, 두뇌 누락·혼합, 생존 개체 0을 포함한다. 같은 바이너리·부동소수점 환경에서 **모든 결정의 206개 float 행 비트·행동 0건 불일치**가 합격이다. 위치·에너지·생사·이벤트 순서·UID도 대조한다. 불일치는 첫 seed/결정/UID/슬롯/채널/비트값을 기록하고 직렬 모드에서 재현한다.
6. **엔진 검증.** 프로젝트 지침에 따라 UBT·dotnet·Editor·Live Coding·MSBuild·ShaderCompileWorker 실행 여부를 확인한 뒤 직접 UE 5.8 UnrealBuildTool로 AdaptiveEcosystemEditor Win64 Development를 한 번 빌드해 완료까지 기다린다. 실제 UE ParallelFor를 사용하는 자동화에서 직렬·병렬을 대조한다. 독립 네이티브 벤치만으로 UE 워커 실행을 입증할 수 없다. 같은 빌드에서 opt-in R10 맵 PIE로 두뇌 로드·여러 결정 따라잡기·정지/재시작·표현 갱신과 기존 네트워크 생성 가드를 확인한다. Insights에서 실행 스레드와 두 장벽, Step 횟수를 확인한다.
7. **성능·활성화 결정.** 동일 하드웨어·최적화 빌드·seed·배치·생존 수·모델을 맞추고 직렬/병렬 측정 순서를 교대한다. 32/128/512/1024 및 밀집 배치에서 워밍업 후 여러 실행의 중앙값과 p95를 기록한다. 측정 항목은 준비·격자 구축, 관측 벽시계, 추론 벽시계, 두 장벽을 포함한 결정 전체, StepSim, scratch 최고 용량이다. 진단 계측 ON/OFF를 분리한다. **제안 채택 기준**은 세 가지다. 동등성 검사를 통과하고, 목표 규모에서 관측+추론 중앙값이 반복해서 개선되며, StepSim p95의 악화 폭이 직렬 반복 측정의 변동폭 이내여야 한다. 규모별 이득이 재현되지 않으면 해당 구간은 직렬로 둔다. 팀원이 직렬 실행을 강제해 비교·복귀할 수 있게 한다.

기존 1,024마리의 5.554ms → 1.649ms는 전체 순회와 격자의 **이웃 탐색 구간** 비교다. 새 병렬화의 기준은 같은 격자에서 **직렬과 병렬**의 관측·추론·결정 벽시계를 직접 비교한 값이다. 병렬 가속률과 활성화 임계값은 구현 후 측정 항목으로 남긴다.
