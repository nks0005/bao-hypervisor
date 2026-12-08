# 1. boot.S — CPU_MASTER 확정 · BSS 클리어 · 부트 배리어

[목차](README.md) | 다음 → [2. cpu_init](02-cpu-sync-ipi.md)

- **주체**: 리셋으로 깨어난 모든 코어 → 그중 1명이 hyp master로 확정
- **하는 일**: 자기가 master인지 판별 → master만 BSS 클리어 → 부트 배리어 해제 → `init()` 진입
- **범위**: C 코드가 시작되기 전, 어셈블리 세계 (`src/arch/armv8/aarch64/boot.S`)

---

## 배경 지식 1 — 리셋 직후의 세계

ARM 보드에 전원이 들어오면(또는 QEMU가 시작되면) 각 코어는 **리셋 벡터**라는 정해진 주소부터 실행을 시작한다. Bao에서는 `boot.S`가 그 시작점이다. 이 시점의 세계는 C 프로그래머가 아는 세계와 다르다.

| 항목 | 리셋 직후 상태 | 의미 |
|------|----------------|------|
| 실행 레벨 | EL2 | `virtualization=on`으로 부팅하면 ARM의 가상화 전용 특권 레벨에서 시작. Linux 같은 게스트는 나중에 EL1에서 켠다 |
| MMU | **off** | 주소 = 물리주소 그대로. 가상주소라는 게 아직 없음 |
| 데이터 캐시 | **off** | 메모리 접근이 전부 느린 경로로 감 |
| 스택 | **없음** | `sp`가 유효하지 않아 C 함수 호출(리턴 주소·지역변수) 불가 → 어셈블리만 |
| 코어 수 | **여러 개가 동시에 같은 코드를 실행** | 누가 먼저랄 것 없이 전원이 boot.S를 돔 |

여기서 생기는 문제 3가지를 boot.S가 순서대로 푼다:

1. **나는 몇 번 코어인가?** → MPIDR 읽기 + 선형 cpuid 계산 (배경 2)
2. **딱 한 번만 해야 하는 일은 누가 하나?** → CPU_MASTER 확정 (본 파일)
3. **C가 돌 수 있는 세계**(스택, 0으로 지워진 BSS) **는 누가 만드나?** → 스택 설치 + BSS 클리어 (본 파일)

> **선착순 가정**: boot.S 주석(L102–106)이 말하듯 Bao는 "부팅 초기엔 한 코어만 활성화돼 있고, 그 코어가 나중에 나머지를 깨운다"고 가정한다(이후 PSCI, [pipeline 12](../bao-vm-bringup-pipeline/12-guest-psci-secondary.md)). 그래서 master 확정에 atomic 연산이 필요 없다. `CPU_MASTER_FIXED` 빌드면 선착순 대신 지정 ID로 정한다.

## 배경 지식 2 — MPIDR과 선형 cpuid

**MPIDR_EL1**(Multiprocessor Affinity Register)은 하드웨어가 박아둔 "이 코어의 물리 주소"다.

```
MPIDR (64bit)  =  [ aff3 | aff2 | aff1 | aff0 ]
                        시스템 | 클러스터 | 코어(클러스터 내 번호)
예) 4코어가 2+2로 두 클러스터에 있으면:
    cpu (0,0) → MPIDR 0x000  cpu (0,1) → 0x001
    cpu (1,0) → MPIDR 0x100  cpu (1,1) → 0x101
```

문제는 이 값이 **연속적이지 않다**는 것. C에서 `struct cpu cpus[N]` 같은 배열 인덱스로 쓰려면 `0, 1, 2, 3` 같은 연속 번호가 필요하다. 그래서 boot.S L69–93이 변환을 한다:

```
선형 cpuid = aff0 + (자기 클러스터 이전까지의 코어 수 합계)
예) MPIDR 0x101 (클러스터1, 코어1), 클러스터당 2코어 → 1 + 2 = 3
```

이후 Bao 전체에서 `cpuid`는 항상 이 **선형 번호**다. `cpu_is_master()`의 비교, `cpu_affinity` 비트맵, 배열 인덱스가 전부 이 값 기준.

## 배경 지식 3 — .bss는 왜 누군가 지워줘야 하나

C의 전역 변수는 초기값 유무로 저장되는 섹션이 갈린다:

```c
int  a = 42;     // .data  — 초기값이 파일(이미지)에 저장됨
int  b;          // .bss   — 초기값 없음. C 규약상 "실행 시작 시 0"이어야 함
spinlock_t lock = SPINLOCK_INITVAL;   // 대부분 0 → 사실상 .bss급 전제
struct cpu_synctoken cpu_glb_sync = { .ready = false };  // 0 덩어리 + false
```

`.bss`는 이미지 파일에 내용이 없다(크기만 기록, ELF의 NOBITS). "실행 시작 시 0"이라는 규약을 **누군가 실제로 0을 써서** 만들어줘야 한다. OS 위 프로그램은 로더/CRT가 해주지만, Bao는 bare-metal이라 **자기 부트 코드가 직접** 지운다. 링커 스크립트가 심볼 `_bss_start` / `_bss_end`로 범위를 알려준다.

**왜 1명이 지워야 하고, 왜 배리어가 필요한가**를 생각해 보면:

```
[나쁜 시나리오]  코어 A가 BSS를 지우는 도중에 코어 B가 그 안의 spinlock을 잡음
                → A가 뒤늦게 0을 덮어써서 B가 잡은 lock이 풀림 → 데이터 레이스
```

그래서: ① master 1명만 지운다 → ② "다 지웠다" 신호를 쓴다 → ③ 나머지는 신호를 기다렸다가 진행한다. 이 ②③이 `_boot_barrier`이고, 신호의 **쓰기/읽기 순서**를 보장하는 게 배경 4의 stlr/ldar다.

## 배경 지식 4 — ARM 메모리 모델: 왜 stlr/ldar인가

ARM은 약한 메모리 모델(weakly ordered)이다. CPU와 캐시 시스템은 성능을 위해 **다른 주소에 대한** load/store를 재배치할 수 있다. 코어 0이

```asm
str  x1, [bss_data]     @ ① 데이터 쓰기
str  x2, [flag]         @ ② "다 썼다" 플래그 쓰기
```

를 이 순서로 실행해도, **코어 1이 관측하는 순서는 ②→①이 될 수 있다.** 코어 1이 flag를 보고 데이터를 읽으면 옛날 값을 읽는다.

이걸 막는 한쪽 날개 쌍이 **release / acquire** 다.

| 명령 | 이름 | 보장 |
|------|------|------|
| `stlr` | STore-reLease | 이 store **이전의 모든 메모리 조작**이 먼저 다른 코어에 보인다 (①→② 순서 고정) |
| `ldar` | LoAD-Acquire | 이 load **이후의 모든 메모리 조작**은 이 load보다 나중에 일어난다 (플래그 확인→데이터 읽기 순서 고정) |

```
master:   [BSS 클리어 전부] ──► stlr (_boot_barrier = 2)     ← release
others:   ldar (_boot_barrier) == 2 될 때까지 폴링 ──► [BSS 사용]  ← acquire
```

이 한 쌍이 있으면 "배리어 값 2를 관측한 코어는 클리어된 BSS를 반드시 관측한다"가 **하드웨어 보장**이 된다. C 레벨에서는 `fence_ord_write()` / `fence_ord_read()`가 같은 역할을 한다(vmm.c L117/121에서 VM 블록 publish에 사용 — [파일 6](06-vmm-entry-smmu-shmem.md)).

- **`isb`** (Instruction Synchronization Barrier): 파이프라인을 비워 이후 명령이 새 상태(여기선 배리어 통과)로 fetch되게 함.
- **`dmb`/`dsb`**: 데이터 접근 순서/완료 장벽. C 코드의 fence 계열이 이것으로 구현됨.

## 배경 지식 5 — VBAR_EL2를 가장 먼저 심는 이유

`VBAR_EL2`(Vector Base Address Register)는 **예외(인터럽트·abort·trap)가 났을 때 점프할 벡터 테이블 주소**다. 부팅 도중에도 예외는 날 수 있다(잘못된 주소 접근 → data abort). VBAR가 쓰레기면 예외 핸들러가 아니라 정체불명 주소로 점프해 디버깅 불가 상태가 된다. 그래서 boot.S는 cpuid 계산보다도 먼저, 유효한 벡터 테이블을 심는다.

---

## 실제 코드

### (a) 벡터 테이블 우선 설치 (boot.S L59–60)

```asm
 59 │	adr	x3, _hyp_vector_table
 60 │	msr	VBAR_EL2, x3
```

**해석** — 리셋 직후 가장 먼저 하는 일 중 하나. `adr`은 PC 상대 주소 계산이라 MMU off 상태에서도 안전.

### (b) MPIDR → 선형 cpuid (boot.S L69–93)

```asm
 69 │	lsr x3, x0, #8        // aff1(클러스터) 추출
 70 │	and x0, x0, #0xFF     // aff0(클러스터 내 코어) 추출
 71 │	and x3, x3, #0xFF
...
 80 │1:                          // 클러스터 누적 루프
 81 │	cmp x5, x3
 82 │	b.ge	2f
...
 86 │	ldr w6, [x4]              // platform의 클러스터별 core_num
...
 89 │	add x7, x7, x6            // x7 = 이전 클러스터들의 코어 수 합
 90 │	b 	1b
 91 │2:
 92*│	and x0, x0, #0xff
 93*│	add x0, x0, x7            // 선형 cpuid = aff0 + 누적
```

**해석** — 배경 지식 2의 공식 그대로. platform 구조체의 `clusters.core_num[]` 배열을 더해 x7을 만들고 aff0와 합산.

### (c) CPU_MASTER 확정 (boot.S L95–119)

```asm
 95 │/* Setting x9 should if set !is_cpu_master */
 96 │#if defined(CPU_MASTER_FIXED)
 97 │   mov x3, CPU_MASTER_FIXED
 98 │   cmp x0, x3
 99 │   cset x9, ne              // x9 = (내 id ≠ 고정 master) ? 1 : 0
100 │   cbnz x9, 1f
101 │#else
102 │/**
103 │ * If the cpu master is not fixed, for setting it, we assume only one cpu is initially activated
104 │ * which later will turn on all the others. Therefore, there is no concurrency when setting
105 │ * CPU_MASTER and no atomic operations are needed.
106 │ */
107 │ .pushsection .data
108 │_master_set:
109 │    .8byte 	0
110 │.popsection
111 │	mov x5, #1
112 │	adr	x3, _master_set
113 │_set_master_cpu:
114*│	ldr w9, [x3]              // 선착 확인
115*│	cbnz w9, 1f               // 이미 누가 master → skip
116*│	str w5, [x3]              // 내가 첫 번째 → master 깃발
117 │#endif
118*│	adr x3, CPU_MASTER
119*│	str x0, [x3]              // master만 도달 → 내 cpuid를 전역 심볼에 기록
120 │1:
```

**해석**

- **x9의 의미**: 이 시점에 설정되고 **이후 어셈블리 전체에서 '!is_master' 플래그로 재사용**되는 레지스터. 1이면 master 아님.
- **L114–116(선착순)**: `_master_set`이 0이면 1을 쓰고 통과. 주석대로 이 시점엔 동시성이 없다는 가정이라 atomic 불필요.
- **L118–119**: master만 여기 도달해 자기 선형 cpuid를 `CPU_MASTER` 전역에 저장. 이후 모든 C 코드의 `cpu_is_master()`(`src/core/inc/cpu.h` L104–107)는 이 값과 자기 id를 비교한다.

### (d) 캐시 무효화 — master는 한 번 더 (boot.S L136–141)

```asm
136 │	mov x0, #0
137 │	bl	boot_cache_invalidate
138*│	cbnz x9, 1f                // master만 아래 #2 실행
139 │	mov x0, #2
140 │	bl	boot_cache_invalidate
141 │1:
```

**해석** — 전원이 레벨 0 캐시 무효화, master는 레벨 2까지 추가 무효화. 캐시 배경은 [파일 3](03-memory-pagepool-config.md) 배경 지식 6.

### (e) BSS 클리어 + 부트 배리어 (boot.S L160–180)

```asm
160 │
161 │	/* If this is bsp (cpu 0) boot_clear bss */
162*│	cbnz x9, 1f                // master 아니면 클리어 skip → L170의 대기 루프로
163 │	ldr	x16, =_bss_start
164 │	ldr	x17, =_bss_end
165 │	bl	boot_clear
166 │
167 │	adr x5, _boot_barrier
168 │	mov x4, #2
169*│	stlr x4, [x5]              // release: "BSS 클리어 완료" 신호
170 │1:
171 │	/* wait for bsp to finish boot_clearing bss */
172 │	ldr x4, =_boot_barrier
173 │2:
174*│	ldar x5, [x4]              // acquire 폴링
175 │	cmp x5, #2
176 │	b.lt 2b
177 │
178 │	isb
179 │
180 │	b init                     // C 세계 진입 (cpu_init부터)
```

`boot_clear` 헬퍼 (L188–196)

```asm
188 │.global boot_clear
189 │boot_clear:
190 │2:
191 │	cmp	x16, x17
192 │	b.ge	1f
193*│	str	xzr, [x16], #8         // 8바이트 0 쓰고 주소 +8 (post-increment)
194 │	b	2b
195 │1:
196 │	ret
```

**해석**

- **L162**: x9가 다시 등장. master(`x9==0`)만 L163–169 실행.
- **L163–165 + L193**: `_bss_start`부터 `_bss_end`까지 8바이트씩 0 기록. 이제 `.bss`의 전역 변수들(배리어 토큰, 스핀락, 포인터들)이 C 규약대로 0이 됐다.
- **L169/L174**: 배경 지식 4의 release/acquire 쌍. master의 클리어 → 신호 쓰기가 순서대로 관측되고, secondary의 신호 관측 → BSS 사용이 순서대로 진행됨.
- **L170–176**: master도 클리어 후 이 루프를 지난다(자기가 쓴 2를 확인하고 바로 통과) — 흐름을 하나로 합치는 구조.
- **L180**: `b init`으로 C의 `init(cpuid)` 진입. 이 다음이 [파일 2](02-cpu-sync-ipi.md).

---

## 왜 master만인가 — 이 단계 요약

| 작업 | 1명인 이유 |
|------|-----------|
| BSS 클리어 | 여럿이 지워도 결과는 같지만, **지우는 중에 다른 코어가 읽/쓰면** 그 값이 0으로 덮임 → 1명이 지우고 배리어로 격리 |
| `_boot_barrier` 해제 | 클리어 완료 신호는 클리어한 당사자만 쓸 수 있음 |
| `CPU_MASTER` 기록 | 이후 모든 'master만' 분기의 기준값이라 정확히 1명이 써야 함 |

## 이해 체크

1. `_master_set` 방식에서 atomic이 필요 없다고 가정하는 근거는? → 부팅 초기엔 코어 1개만 활성(나머지는 나중에 PSCI로 기동)이라 경쟁 자체가 없다.
2. `stlr` 없이 일반 `str`로 `_boot_barrier`를 쓰면 무엇이 깨지나? → 신호가 BSS 클리어보다 먼저 다른 코어에 보일 수 있어, secondary가 지워지지 않은 BSS를 쓸 수 있다.
3. 선형 cpuid가 필요한 이유는? → MPIDR은 비연속적(aff 필드)이라 배열 인덱스·비트맵으로 못 씀. `cpus[]`, `cpu_affinity` 등 전부 선형 번호 기준.
4. x9 레지스터는 이 파일에서 어떤 역할을 하나? → CPU_MASTER 확정 시 설정된 '!is_master' 플래그. 캐시 무효화(L138), BSS 클리어(L162) 분기에 재사용.

---

[목차](README.md) | 다음 → [2. cpu_init — 배리어 토큰 + IPI 테이블](02-cpu-sync-ipi.md)
