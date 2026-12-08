# 7. 총정리 — 두 master 모델 · publish 패턴 · 전체 타임라인

← [6. vmm 진입부](06-vmm-entry-smmu-shmem.md) | [목차](README.md)

- **주제**: 파일 1~6을 관통하는 설계 원리를 하나로 묶기
- **핵심 질문**: ① 왜 '전역은 1명'인가 ② master가 만든 것을 다른 코어가 어떻게 안전하게 받나 ③ hyp master와 VM master는 어떻게 다른가

---

## 1. 설계 원리: "전역 1벌은 master가, 코어별은 전원이"

파일 1~6의 모든 master 분기는 사실 규칙 하나로 설명된다:

```
자원이 보드(또는 VM)에 1벌뿐인가?  ──yes──► master 1명이 초기화 → publish → 전원이 사용
            │no (코어별)
            ▼
        전원이 각자 초기화
```

| 분류 | 예 (파일) |
|------|-----------|
| 전역 1벌 → master | BSS(1), cpu_glb_sync(2), 페이지 풀·config(3), UART(4), GICD·IRQ 테이블(5), vm_pt_dscr·SMMU·shmem 테이블·vm_assign(6) |
| 코어별 → 전원 | struct cpu·메시지 큐(2), hyp AS(3), ICC SRE·GICR·IRQ enable(5), HCR·VTCR·CNTFRQ 기록(6) |

**왜 이렇게 나눴나**: Bao는 스케줄러 없는 static partitioning이라, 부팅 초기화를 "누가 언제" 하는지가 시스템 정확성의 전부다. 전역 자원을 1명이 만들고 나머지가 받는 단방향 흐름으로 만들면, 경합 윈도우가 사라지고 검증 가능한 순서가 된다.

## 2. publish 패턴 3종 — "만든 것"을 건네는 방법

master의 초기화는 **쓰기**로 끝나지 않는다. 다른 코어가 그 결과를 **올바른 순서로 관측**해야 완성이다. 이 레포에 등장하는 수단은 3가지.

### 패턴 A — release/acquire 짝 (stlr/ldar, fence_ord_*)

```
master:  데이터 쓰기 → stlr (또는 fence_ord_write) → 플래그 쓰기
others:  플래그 폴링 (ldar 또는 fence_ord_read) → 데이터 사용
```

| 사용처 | 플래그 | 파일 |
|--------|--------|------|
| BSS 클리어 완료 | `_boot_barrier = 2` (boot.S L167–176) | 1 |
| VM 블록 install 정보 | `install_info_ready` (vmm.c L117–121) | VM 단계 |
| 컬러 PTE / 토큰 재초기화 신호 | `shared_pte` (mmu/mem.c L851–856, L909–914) | 3 |

### 패턴 B — 카운팅 배리어 (cpu_glb_sync, vm->sync, root_sync)

"N명이 모였다" 자체가 신호. 데이터 가시성은 spinlock의 release/acquire + fence에 기대(파일 2 배경 3).

| 토큰 | 인원 | 쓰이는 곳 |
|------|------|-----------|
| `cpu_glb_sync` | 보드 전체 코어 | 부팅 전 구간(파일 2~6) — master가 cpu_init에서 초기화 |
| `vm_assign[i].root_sync` | 그 VM의 cpu_num | vm_init 첫 배리어 — master가 vmm_init에서 초기화(파일 6) |
| `vm->sync` | 그 VM의 cpu_num | vm_init B~F 단계 — **VM master**가 A 단계에서 초기화 |

### 패턴 C — 플래그 + 스핀 (console_ready 등)

```
master:  준비 완료 후 플래그 = true (fence 동반)
others:  사용 시점마다 while (!flag) 스핀
```

| 사용처 | 비고 |
|--------|------|
| `console_ready` (console.c L36, L45) | 배리어(L39)와 병행 — 시점 고정이 아니라 "언제든 쓰기 전 확인"용 |

> 배리어(B)와 플래그+스핀(C)의 차이: B는 "단계의 경계"에서 전원이 한 번에 풀리는 것, C는 각자 필요할 때 확인하는 것. 콘솔처럼 사용 시점이 제각각이면 C가 맞다.

## 3. fence 계열 치트시트 (이 레포 기준)

| 도구 | 위치 | 종류 | 하는 일 |
|------|------|------|---------|
| `stlr` / `ldar` | boot.S | release / acquire | 단일 변수 publish의 양끝 (파일 1 배경 4) |
| `fence_ord_write()` / `fence_ord_read()` | vmm.c, mmu/mem.c | C 레벨 순서 장벽 | A 패턴의 C 버전 |
| `fence_sync_write()` | cpu.c L52, console.c L31 | 쓰기 완료 동기화 | 큐 push 후 IPI / MMIO 설정 후 플래그 |
| spinlock lock/unlock | 전반 | acquire/release 내장 | 임계구역 + 순서 보장 겸임 |
| `ISB` | boot.S, gic.c | 명령 동기화 | 레지스터 변경(VTTBR, SRE) 이후 fetch에 반영 |
| TLB invalidation (`tlb_vm_inv_all`) | armv8-a/vm.c | 주소 변환 캐시 비우기 | 페이지테이블 변경을 변환기에 반영 |

## 4. 두 master 비교표

| | **hyp master** (`cpu_is_master()`) | **VM master** (`vm->master`) |
|---|---|---|
| 인원 | 보드 전체 1명 | VM당 1명 |
| 결정 | boot.S — 선착순 또는 `CPU_MASTER_FIXED` | `vmm_assign_vcpu` — affinity 내 첫 합류자 |
| 판별 | `cpu()->id == CPU_MASTER` (전역 심볼) | `vm->master == cpu()->id` (VM 구조체 필드) |
| 임기 | 리셋 ~ `vmm_assign_vcpu` 직전 | vmm_assign_vcpu ~ vm_init 완료(F 단계) |
| 대상 | hyp 자신의 전역 자원 | 그 VM의 공유 자원 |
| 하는 일 | BSS·페이지 풀·config·UART·GICD·SMMU·shmem 테이블·vm_assign | vm/vcpu 블록 할당·메타·빈 stage-2 AS·VGIC·region/dev/ipc 맵 |
| 배리어 | `cpu_glb_sync` (전체 인원) | `root_sync` → `vm->sync` (VM 인원) |
| 상세 | 이 폴더 파일 1~6 | [pipeline 05, 08, 09, 10](../bao-vm-bringup-pipeline/README.md) |

**관계**: 독립적인 두 축이라 같은 코어일 수도 아닐 수도 있다.

```
4코어 예)  VM0 = cpu0,1   VM1 = cpu2,3

cpu0 = hyp master + VM0 master   ← 겸임
cpu1 = (역할 없음)               ← VM0 secondary
cpu2 = VM1 master                ← hyp master 아니어도 VM master 가능
cpu3 = (역할 없음)
```

hyp master의 임무가 끝나는 정확한 지점은 `vmm_assign_vcpu` 진입 — 여기서부터는 모든 코어가 대등하게 lock을 잡고 자기 VM에 합류하며, 먼저 온 코어가 그 VM의 master를 계승한다.

## 5. 전체 타임라인 (파일 1~6 + 이후)

```
리셋
 │ boot.S        전원 동시 실행 → CPU_MASTER 1명 확정 ─────────────┐
 │               master: BSS 클리어 → stlr로 해제        [파일 1]  │ 패턴 A
 ▼
init() ─ cpu_init        master: cpu_glb_sync·IPI 테이블  [파일 2] ─┤
         │               ══ 배리어 ①                              │
         ├─ mem_init     master: 풀·config·예약          [파일 3] ─┤
         │               ══ 배리어 ② (+컬러링은 패턴 A)            │ 패턴 B
         ├─ platform_init master: 핀 mux·클럭            [파일 4] ─┤  (전부
         ├─ console_init  master: UART → 배너            [파일 4] ─┤ cpu_glb_sync)
         │               ══ 배리어 + console_ready(패턴 C)         │
         ├─ interrupts    master: GICD·IRQ 예약          [파일 5] ─┤
         │               ══ 배리어                                │
         └─ vmm_init 진입 master: parange·SMMU·shmem·vm_assign     │
                                        [파일 6] ─────────────────┘
                         ══ 배리어
 ▼
vmm_assign_vcpu     ★ hyp master 임무 끝. 전원이 대등하게 VM에 합류
 │                  첫 합류자 = VM master (이후 pipeline 03~10)
 ▼
vm_init (0~F)       VM master 주도, vm->sync 배리어로 VM 내부 동기화
 ▼
vcpu_run → eret → 게스트 EL1 부팅 → PSCI CPU_ON으로 secondary 기동
```

## 6. 이 모델에서 깨지는 것들 (운영 관점)

| 증상 | 원인 후보 |
|------|-----------|
| 부팅이 배너 전에 멈춤 | BSS/배리어 문제, 또는 `platform.cpu_num`과 실제 코어 수 불일치 → `cpu_glb_sync` 인원 부족/초과로 영구 대기 |
| 배너 후 첫 배리어에서 멈춤 | 어떤 코어가 init에 진입 못함(affinity 설정, 코어 기동 실패) |
| VM 배정 후 멈춤 | config의 `cpu_num`과 `cpu_affinity` 비트 수 불일치 → `vm->sync`/`root_sync` 인원 불일치 (VM 단계 데드락의 대표 원인) |
| 로그가 섞임/안 나옴 | `console_ready` 전 출력 시도 또는 UART 클럭/핀 설정 오류 |
| 임의 IRQ ERROR | VM에 안 배정된 디바이스 IRQ가 enable됨 — gicd known state + 소유권 모델(파일 5) 참조 |

배리어 인원 수는 config에서 오는 값(`platform.cpu_num`, `platform.cpu_num` of each VM)이라, **코어 수·affinity·cpu_num 세 가지가 서로 맞는지**가 데드락 진단의 첫 체크포인트다.

## 7. 종합 이해 체크

1. hyp master가 만드는 배리어 토큰 3개와 각각의 인원은? → `cpu_glb_sync`(보드 전체), `vm_assign[i].root_sync`(VM별 cpu_num), 그리고 IPI 테이블(토큰은 아니지만 전역 1벌). `vm->sync`는 VM master가 만든다.
2. publish 패턴 A와 B의 선택 기준은? → 1:다 "단계 경계"면 B(배리어), 특정 데이터 1개의 인도면 A(release/acquire 플래그).
3. 왜 `vm_pt_dscr` 패치는 master인데 `VTCR` 기록은 전원인가? → 테이블은 전역 공유 1벌, VTCR은 코어별 레지스터.
4. hyp master와 VM master가 다른 코어일 수 있는 이유는? → VM master는 affinity 범위 내 첫 합류자라서, hyp master가 속하지 않은 VM의 master는 반드시 다른 코어다.
5. `cpu_glb_sync`가 컬러링 구간에서 재초기화되는 이유는? → 이미지 통째 복사에 토큰 메모리 자체가 포함되기 때문(파일 3, 3-8).

---

← [6. vmm 진입부](06-vmm-entry-smmu-shmem.md) | [목차](README.md)
