# Load path — `boot.S` → `init` → guest

> **Claim:** QEMU가 bao를 EL2에 올리면 **한 코어가 `boot.S`로 몸을 세우고**, `cpu_init`에서 나머지를 깨운 뒤, **고정 순서 `init()`** 으로 hyp를 켠 다음 `vmm_init`→guest로 넘어간다.  
> **관측:** `[boot]`/`[init]`/`[sync]`/`[psci]` 번호·태그가 코드 주석과 1:1 (`BOOT_TRACE=y`).

코드: `src/arch/armv8/aarch64/boot.S`, `src/core/init.c`, `configs/qemu-test/config.c`  
연결: [cpu_wake.md](cpu_wake.md) · [qemu-print.md](qemu-print.md) · [linker_addr.md](linker_addr.md)

---

## 0. 30초 복습

```bash
./configs/run/run.sh          # 빌드+실행
./configs/run/run.sh --run-only
```

```text
[boot] 1..10     ← CPU0만 로그 (secondary 아직 off + MPIDR 필터)
[init] 1 cpu_init
[psci] CPU_ON…   ← 여기서 secondary 기동
[sync] cpu0..3…  ← 전원 barrier
…
Bao Hypervisor …
[vmm] cpu0 ERET → guest
[vmm] cpu1..3 powerdown (PSCI OFF vCPU)
guest: hello… (vCPU0)
```

---

## 1. 멘탈 모델

```text
리셋
  └─ pCPU0: boot.S (MMU off→on) → init()
                │
                ├─ cpu_init: PSCI로 pCPU1..3 깨움 → 그들도 boot.S→init
                ├─ cpu_glb_sync: 물리 코어 전원 합류
                ├─ mem / console / GIC
                └─ vmm_init: affinity 0xF → 4 vCPU 배정
                       ├─ vCPU0 ON  → ERET guest
                       └─ vCPU1..3 OFF → hyp powerdown (guest CPU_ON 대기)
```

**의존 순서 = `init.c` 호출 순서.** 한 단계 건너뛰면 다음이 전제로 삼는 자원이 없음.

---

## 2. Why 이 순서인가

| 단계 | 없으면 |
|---|---|
| `cpu_init` 먼저 | id/sync/msg 큐 없이 mem·IPI 불가 |
| `mem_init` | console map·page pool 불가 |
| `console_init` 후 배너 | 공식 printk 경로 |
| `interrupts_init` 후 `vmm` | 물리 GIC 없이 VGIC/게스트 IRQ 불가 |
| `vmm_init` 마지막 | VM은 hyp 서브시스템 위에만 존재 |

---

## 3. 앵커 — boot.S `[boot] 1..10`

파일: `src/arch/armv8/aarch64/boot.S` — 엔트리 `_el2_entry` / `_reset_handler`

| # | 하는 일 |
|---|---|
| 1 | MPIDR → cpu id (`mpidr_to_cpu_id`) |
| 2 | `img_addr` ← 로드 베이스 ([linker_addr.md](linker_addr.md)) |
| 3 | `VBAR_EL2` |
| 4 | cpu id linearize |
| 5 | `CPU_MASTER` 확정, `x9=!master` |
| 6 | cache invalidate + `ic iallu` |
| 7 | `boot_arch_profile_init` — MMU ON → VA `0xfd80…` |
| 8 | SP (`tpidr_el2` + stack) |
| 9 | master: BSS + `_boot_barrier=2` |
| 10 | barrier 대기 → **`b init`** (`x0=cpu_id`) |

초기엔 **pCPU0만** 이 경로. secondary는 [cpu_wake.md](cpu_wake.md).

---

## 4. 앵커 — init.c `[init] 1..8`

파일: `src/core/init.c` — `void init(cpuid_t cpu_id)`

| # | 호출 | 파일 | qemu-test 관측 |
|---|---|---|---|
| 1 | `cpu_init` | `cpu.c` | `[psci]` + `[sync] cpu_glb@cpu_init` |
| 2 | `mem_init` | `mem.c` | `[sync] …@mem_init#1/2` |
| 3 | `platform_init` | `platform.c` | virt ≈ no-op |
| 4 | `console_init` | `console.c` | PL011 map |
| 5 | banner | master만 | `Bao Hypervisor …` |
| 6 | `interrupts_init` | `interrupts.c` | `[sync] …@interrupts_init` |
| 7 | `vmm_init` | `vmm.c` | ERET / PSCI OFF / guest |
| 8 | `while(1)` | — | 정상 시 미도달 |

---

## 5. 멀티코어 sync 태그

config: `cpu_affinity=0xF`, `cpu_num=4` (`configs/qemu-test/config.c`)  
QEMU: `-smp 4`

| 태그 | 의미 |
|---|---|
| `cpu_glb@*` | **보드 전원** `cpu_glb_sync` (`n=platform.cpu_num`) |
| `vm->sync@*` | **이 VM vCPU들**끼리 |
| `ERET -> guest` | vCPU0만 (arch PSCI ON) |
| `powerdown (PSCI OFF…)` | vCPU1..3 — guest SMP 미구현 |

실기 감각: hyp sync ≠ guest SMP. Linux도 primary가 secondary `CPU_ON`.

---

## 6. 실패 모드

| 증상 | 의심 |
|---|---|
| `[boot]`만 있고 멈춤 | MMU/UART map (`BOOT_TRACE` identity / console) |
| `[sync] enter`만 있고 leave 없음 | 어떤 코어가 barrier 미도달 / `platform.cpu_num` 불일치 |
| guest 안 보임, `ERET`는 있음 | guest 크래시·UART passthrough |
| guest만 없고 `powerdown PSCI OFF`만 | **정상** (vCPU0만 ON) |

---

## 7. Self-check

1. `[boot] 1..10`이 한 줄기인 이유 두 가지는?  
2. `cpu_glb`와 `vm->sync` 차이는?  
3. guest 한 줄만 나오면 CPU가 1개뿐인가?

<details><summary>답</summary>

1. secondary는 아직 PSCI 전 / `BOOT_TRACE`는 MPIDR==0만 출력.  
2. 물리 코어 전원 vs 한 VM에 배정된 vCPU 집합.  
3. 아님. pCPU 4 + vCPU 4 배정이나 **vCPU0만 PSCI ON**.

</details>

---

## 8. 재방문

- **기억:** boot 10보 → init 의존 사슬 → pCPU sync vs vCPU PSCI  
- **실행:** `run.sh`로 태그 대조  
- **다음:** wake 디테일 [cpu_wake.md](cpu_wake.md), 출력 [qemu-print.md](qemu-print.md)
