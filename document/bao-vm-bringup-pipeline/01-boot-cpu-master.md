# 1. boot.S → CPU_MASTER 확정

[목차](README.md) | 다음 → [2. init](02-init.md)

- **주체**: hyp BSP (`cpu_is_master`)
- **요약**: 보드 전체의 hyp 마스터(BSP) 1명을 정하는 어셈블리
- **왜 필요한가**: BSS 클리어·전역 초기화처럼 딱 한 번만 해야 하는 일의 주체를 부팅 최초에 확정해야, 이후 `cpu_is_master()` 분기가 전부 이 값에 기댈 수 있음.

**개념 보충**

- 리셋 직후 모든 코어가 같은 boot.S를 실행. 이 시점엔 MMU·캐시 off, 스택도 아직 없음.
- MPIDR은 하드웨어가 박아둔 물리 코어 주소(aff0=코어, aff1=클러스터 …). Bao는 이걸 0..N-1 선형 cpuid로 변환해 배열 인덱스로 씀 — L92–93이 그 변환의 꼬리.
- 이후 흐름: master만 BSS 클리어 → `_boot_barrier`로 전파 → 전원이 `init(cpu_id)`로 진입.

> **코드 포인트**: `#else` 경로에서 w9는 `_master_set`의 값 그 자체. 0이면(선착) master로 진행하고, 1이면 1f로 점프 — 이 w9가 이후 '!is_master' 플래그로 계속 재사용됨(L162의 BSS clear skip 등).

## `src/arch/armv8/aarch64/boot.S` (L91–120)

```asm
 91 │ 2:
 92*│     and x0, x0, #0xff
 93*│     add x0, x0, x7
 94 │
 95 │     /* Setting x9 should if set !is_cpu_master */
 96 │ #if defined(CPU_MASTER_FIXED)
 97 │    mov x3, CPU_MASTER_FIXED
 98 │    cmp x0, x3
 99 │    cset x9, ne
100 │    cbnz x9, 1f
101 │ #else
102 │ /**
103 │  * If the cpu master is not fixed, for setting it, we assume only one cpu is initially activated
104 │  * which later will turn on all the others. Therefore, there is no concurrency when setting
105 │  * CPU_MASTER and no atomic operations are needed.
106 │  */
107 │  .pushsection .data
108 │ _master_set:
109 │     .8byte  0
110 │ .popsection
111 │     mov x5, #1
112 │     adr x3, _master_set
113 │ _set_master_cpu:
114*│     ldr w9, [x3]
115*│     cbnz w9, 1f
116*│     str w5, [x3]
117 │ #endif
118*│     adr x3, CPU_MASTER
119*│     str x0, [x3]
120 │ 1:
```

**해석**

- **L92–93** — MPIDR aff0(x0) + 클러스터당 코어 수 누적(x7)으로 자기 물리 cpuid를 계산.
- **L96–100** — `CPU_MASTER_FIXED` 빌드면 그 ID와 비교만. `cset ne` → x9 = 'master 아님' 플래그.
- **L114–116** — 고정이 아니면 선착순: `_master_set`이 0이면 1을 쓰고 통과, 이미 1이면 cbnz로 skip. 주석대로 이 시점엔 한 코어만 깨어 있다고 가정해서 atomic 불필요.
- **L118–119** — master만 도달 → 자기 cpuid를 `CPU_MASTER` 심볼에 저장. 이후 `cpu_is_master()`가 이 값을 읽음.

## `src/core/inc/cpu.h` (L104–107)

```c
104 │ static inline bool cpu_is_master(void)
105 │ {
106*│     return cpu()->id == CPU_MASTER;
107 │ }
```

**해석**

- **L106** — boot.S L118–119가 쓴 `CPU_MASTER`와 자기 id 비교. 이 한 줄이 init/mem/vmm 등 모든 'master만' 분기의 기준.

---

[목차](README.md) | 다음 → [2. init](02-init.md)
