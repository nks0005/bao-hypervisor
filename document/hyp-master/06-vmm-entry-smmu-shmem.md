# 6. vmm_init 진입부 — HCR · parange · SMMU · shmem · remio · vm_assign

← [5. interrupts](05-interrupts-gic.md) | [목차](README.md) | 다음 → [7. 총정리](07-master-model-summary.md)

- **주체**: hyp master (일부는 전원 공통)
- **하는 일**: 가상화 모드 설정(HCR, 전원) → stage-2 규격 확정(master) → SMMU 초기화(master) → shmem·remio 준비(master) → VM 배정 운동장(vm_assign) 초기화(master)
- **코드**: `src/core/vmm.c` L128–142, `src/arch/armv8/vmm.c` L10–22, `armv8-a/aarch64/vmm.c` L10–53, `armv8-r/vmm.c` L15–50, `armv8-a/iommu.c` L12–20, `src/core/shmem.c`, `src/core/remio.c`

---

## 배경 지식 1 — HCR_EL2: 가상화의 총괄 스위치

`HCR_EL2`(Hypervisor Configuration Register)는 "게스트 세계를 어떻게 trap하고 가상화할지"의 비트 모음. EL2 주소공간 제어 레지스터라 **코어마다 따로** 있어 전원이 각자 설정한다(master 전용 아님 — 여기 나오는 이유는 vmm_init 흐름상 첫 호출이기 때문).

Bao가 켜는 비트(`arch/armv8/vmm.c` L14–17, 비트 번호는 `arch/armv8/inc/arch/sysregs.h`):

| 비트 | 번호 | 의미 | Bao에서 하는 일 |
|------|------|------|------------------|
| `VM` | 0 | stage-2 변환 enable | 게스트의 모든 IPA→PA 변환 활성화 — 격리의 스위치 |
| `FMO` | 3 | FIQ를 EL2로 | 물리 FIQ를 게스트가 아니라 hyp가 먼저 받음 |
| `IMO` | 4 | IRQ를 EL2로 | 물리 IRQ를 hyp가 먼저 받음 → 파일 5의 소유권 분기로 |
| `TSC` | 19 | SMC trap | 게스트의 SMC(PSCI 등)를 hyp가 받아 처리 — [pipeline 12](../bao-vm-bringup-pipeline/12-guest-psci-secondary.md)의 CPU_ON이 이 경로 |
| `RW` | 31 | EL1은 AArch64 | 게스트가 64비트로 실행 |
| `APK`/`API` | 40/41 | Pointer Authentication | 포인터 인증 관련 trap 설정(aarch64) |

## 배경 지식 2 — 물리주소 크기(PARange)와 페이지테이블 레벨

4KiB granule의 AArch64 페이지테이블은 레벨당 9비트(엔트리 512개)씩 주소를 나눠 쓴다:

```
48비트 주소 = [ L0: 9 | L1: 9 | L2: 9 | L3: 9 | 페이지 내 12 ]   ← 4레벨 (48/39/30/21에서 시작)
40비트 주소 =         [ L1: 9 | L2: 9 | L3: 9 | 페이지 내 12 ]   ← L1부터 시작 (3레벨)
```

CPU마다 지원하는 물리주소 크기가 다르고, 그 값은 `ID_AA64MMFR0_EL1.PARange`로 읽는다. 이 레포의 매핑 테이블(`armv8-a/page_table.c` L49):

```c
size_t parange_table[] = { 32, 36, 40, 42, 44, 48 };
```

stage-2 규격 구조체(같은 파일 L40–45)는 48비트 기준 4레벨로 시작:

```c
struct page_table_dscr armv8_pt_s2_dscr = {
    .lvls = 4,
    .lvl_wdt = (size_t[]){ 48, 39, 30, 21 },   // 각 레벨이 커버하는 최상위 비트
    .lvl_off = (size_t[]){ 39, 30, 21, 12 },   // 각 레벨 인덱스의 시작 비트
    .lvl_term = (bool[]){ false, true, true, true },
};
```

**규칙: PA < 44비트 → L0를 건너뛰고 L1부터(3레벨).** vmm_arch_init_tcr의 master 블록은 이 조정을 수행한다 — 배열을 한 칸씩 앞으로 시프트하고 `lvls`를 3으로.

> 왜 "전 코어의 최솟값"인가: 이기종(heterogeneous) 보드에서 코어마다 PARange가 다르면, vCPU가 어느 코어에서든 같은 stage-2를 쓰려면 **모두가 지원하는** 크기 = 최솟값이어야 한다(코드 주석 L12–18이 설명).

## 배경 지식 3 — VTCR_EL2 / VTTBR_EL2: stage-2의 두 레지스터

| 레지스터 | 역할 | 설정 시점 |
|----------|------|-----------|
| `VTCR_EL2` | stage-2 **규격**: 입력 주소 크기(T0SZ), granule(TG0), 시작 레벨(SL0), 캐시/공유 속성 | 이 파일 — 전 코어 공통값을 master가 확정, 전원이 각자 기록 |
| `VTTBR_EL2` | stage-2 **테이블 위치**: 루트 PT 물리주소 + VMID | [pipeline 09](../bao-vm-bringup-pipeline/09-e-vm-arch-init.md) E 단계 — VM마다, 전원이 각자 |

`T0SZ = 64 - PA크기`(입력 주소 = 64 - T0SZ 비트)라, parange가 정해져야 VTCR 값이 완성된다 — 순서가 master 확정 → 배리어 → 전원 기록인 이유.

**VMID와 TLB**: TLB(변환 캐시) 엔트리는 VMID 태그로 VM을 구분한다. VTTBR에 VMID를 싣는 이유다. VM 전환 시 TLB invalidation(`tlb_vm_inv_all`)이 필요한 것도 이 캐시 때문.

## 배경 지식 4 — SMMU(IOMMU): DMA도 우회하면 안 된다

stage-2는 CPU의 접근만 막는다. **DMA 디바이스**(네트워크 카드, 디스크 컨트롤러…)는 CPU를 거치지 않고 직접 메모리를 읽고 쓴다 — VM에 디바이스를 pass-through해주면 그 디바이스의 DMA로 다른 VM 메모리를 마음대로 건드릴 수 있다.

**SMMU**는 디바이스와 메모리 사이에 있는 두 번째 MMU:

```
디바이스 --(stream ID)--> [ SMMU ] --번역된 주소--> 메모리
                             │  stream ID로 어느 VM의 디바이스인지 식별
                             │  context bank: VM별 번역 설정(TCR/TTBR0)
                             └─ VM의 stage-2와 같은 페이지테이블 형식 사용
```

- **stream ID**: SoC에서 디바이스를 식별하는 하드웨어 ID. config의 `dev->id`.
- **context bank**: stream별 번역 컨텍스트. 이 레포의 `smmuv2.c`(L226–236)가 VM의 루트 PT와 같은 parange 규칙으로 `TCR`/`TTBR0`를 쓰는 것을 보면, **VM의 stage-2 테이블을 SMMU가 재사용**하는 구조임을 알 수 있다 — CPU 경로와 DMA 경로가 같은 변환을 탄다.
- 부팅 때 master의 `smmu_init`은 이 하드웨어 전체를 초기화하고, 실제 VM별 매핑은 VM master가 F 단계에서 추가([pipeline 10](../bao-vm-bringup-pipeline/10-f-regions-dev-ipc.md) L228–237).

## 배경 지식 5 — shmem: VM 간 zero-copy 공유 메모리

static partitioning에서도 VM끼리 데이터를 주고받을 경로가 필요하다(예: 리눅스 VM ↔ RTOS VM). Bao의 방식:

```
같은 물리 페이지를  VM0의 IPA 0x8000_0000 에도 맵
                    VM1의 IPA 0x9000_0000 에도 맵   →  복사 없이(zero-copy) 서로 보임
```

config의 `shmemlist[]`에 "이 물리 구간을 공유" 또는 "크기만 정함(phys는 부팅 때 할당)"으로 선언. 후자는 페이지 풀에서 물리 페이지를 확보해줘야 하는데, 이것이 master의 `shmem_alloc`이다. 실제 각 VM의 stage-2에 맵는 것은 VM master(F 단계 `vm_init_ipc`).

## 배경 지식 6 — remio: remote I/O

디바이스를 한 VM이 소유하고, 다른 VM이 그 디바이스 기능을 "원격 호출"로 쓰게 하는 프레임워크(backend/frontend). 전역 오브젝트 풀·디바이스 리스트가 필요하고, config의 `remio_devs` 정의로 backend 디바이스를 생성한다 — 전부 전역 자료구조라 master 1명이 초기화.

## 배경 지식 7 — (armv8-r) generic timer와 CNTFRQ

ARM generic timer는 모든 코어가 공유하는 **system counter**(항상 증가하는 카운터)와 코어별 비교기로 동작한다. 주파수(Hz)를 알아야 "몇 틱 = 몇 ms"를 계산할 수 있고, 게스트는 이 값을 `CNTFRQ_EL0`에서 읽는다.

armv8-r에서 이 값의 출처 우선순위(코드 L18–36): ① `CNTFRQ_EL0`에 이미 값이 있음(펌웨어가 설정) → ② config의 `fixed_freq` → ③ system counter를 직접 켜고 `CNTDIF0`에서 판독. master가 정한 값을 배리어로 공유하고 전원이 각자 `CNTFRQ_EL0`에 기록한다.

---

## 실제 코드

### 골격 — vmm_init 진입부 (vmm.c L128–142)

```c
128 │ void vmm_init()
129 │ {
130*│     vmm_arch_init();        // (a) HCR은 전원 / parange·timer는 master
131*│     vmm_io_init();          // (c) SMMU — master
132*│     shmem_init();           // (d) — master
133*│     remio_init();           // (e) — master
134 │
135*│     if (cpu_is_master()) {
136 │         for (size_t i = 0; i < CONFIG_VM_NUM; i++) {
137*│             vm_assign[i].lock = SPINLOCK_INITVAL;
138*│             cpu_sync_init(&vm_assign[i].root_sync, config.vmlist[i].platform.cpu_num);
139 │         }
140 │     }
141 │
142*│     cpu_sync_barrier(&cpu_glb_sync);   // ← 이 배리어 이후 vmm_assign_vcpu 시작
```

### (a) HCR_EL2 — 전원 공통 (armv8/vmm.c L10–22)

```c
 10 │ void vmm_arch_init()
 11 │ {
 12 │     vmm_arch_profile_init();        // (b)로 — 프로파일별 master 작업
 13 │
 14*│     uint64_t hcr = HCR_VM_BIT | HCR_IMO_BIT | HCR_FMO_BIT | HCR_TSC_BIT;
 15 │
 16 │     if (DEFINED(AARCH64)) {
 17*│         hcr |= HCR_RW_BIT | HCR_APK_BIT | HCR_API_BIT;
 18 │     }
 19 │
 20*│     sysreg_hcr_el2_write(hcr);
 21 │
 22*│     sysreg_cptr_el2_write(0);
 23 │ }
```

**해석** — 배경 지식 1의 비트 조합을 **전원**이 각자 기록. 이 시점부터 물리 IRQ/FIQ는 hyp로 들어오고(파일 5의 분기), 게스트의 SMC는 trap된다.

### (b-1) aarch64 — parange 확정 (aarch64/vmm.c L10–53)

```c
 21*│     static size_t min_parange = 0x7;       // 최댓값으로 시작해서
 24*│     size_t temp_parange = sysreg_id_aa64mmfr0_el1_read() & ID_AA64MMFR0_PAR_MSK;
 25 │     spin_lock(&lock);
 26*│     if (temp_parange < min_parange)
 27*│         min_parange = temp_parange;         // 전원이 최솟값을 모음
 29 │     spin_unlock(&lock);
 31*│     cpu_sync_barrier(&cpu_glb_sync);        // ← 전원의 보고 완료
 32*│     if (cpu_is_master()) {
 34*│         parange = min_parange;              // master가 최종 확정
 35*│         if (parange_table[parange] < 44) {  // L1 시작으로 조정
 36 │             for (size_t i = 0; i < vm_pt_dscr->lvls - 1; i++) {
 37*│                 vm_pt_dscr->lvl_wdt[i] = vm_pt_dscr->lvl_wdt[i + 1];
 38*│                 vm_pt_dscr->lvl_off[i] = vm_pt_dscr->lvl_off[i + 1];
 39*│                 vm_pt_dscr->lvl_term[i] = vm_pt_dscr->lvl_term[i + 1];
 40 │             }
 41*│             vm_pt_dscr->lvl_wdt[0] = parange_table[parange];
 42*│             vm_pt_dscr->lvls = vm_pt_dscr->lvls - 1;
 43 │         }
 44 │     }
 46*│     cpu_sync_barrier(&cpu_glb_sync);        // ← 규격 publish
 48 │     uint64_t vtcr = VTCR_RES1 | ((parange << VTCR_PS_OFF) & VTCR_PS_MSK) | VTCR_TG0_4K |
 49 │         VTCR_ORGN0_WB_RA_WA | VTCR_IRGN0_WB_RA_WA | VTCR_T0SZ(64 - parange_table[parange]) |
 50 │         VTCR_SH0_IS | ((parange_table[parange] < 44) ? VTCR_SL0_12 : VTCR_SL0_01);
 52*│     sysreg_vtcr_el2_write(vtcr);            // 전원이 각자 VTCR 기록
```

**해석** — 배경 지식 2/3의 구현. 수집(전원) → 확정·테이블 패치(master) → publish(배리어) → 기록(전원)의 4단계.

### (b-2) armv8-r — timer_freq 확정 (armv8-r/vmm.c L15–50)

```c
 17*│     if (cpu_is_master()) {
 18*│         unsigned long cur_cntfrq = sysreg_cntfrq_el0_read();
 19*│         if (cur_cntfrq != 0UL) {
 20*│             timer_freq = (uint32_t)cur_cntfrq;            // ① 펌웨어 설정값
 21*│         } else if (platform.arch.generic_timer.fixed_freq != 0) {
 22*│             timer_freq = (uint32_t)platform.arch.generic_timer.fixed_freq;  // ② config
 23 │         } else {
 33*│             timer_ctl->CNTCR |= GENERIC_TIMER_CNTCTL_CNTCR_EN;   // ③ counter 켜고
 36*│             timer_freq = (uint32_t)timer_ctl->CNTDIF0;           //    하드웨어 판독
...
 43*│     cpu_sync_barrier(&cpu_glb_sync);        // ← publish
 45 │     /* Program CNTFRQ_EL0 and verify. */
 46*│     sysreg_cntfrq_el0_write(timer_freq);    // 전원이 각자 기록 + 검증(L47)
```

### (c) SMMU — io_init → iommu_arch_init (mmu/io.c L14–17, armv8-a/iommu.c L12–20)

```c
 12 │ bool iommu_arch_init(void)
 13 │ {
 14*│     if (cpu_is_master() && platform.arch.smmu.base) {
 15*│         smmu_init();        // SMMU 하드웨어 전체 초기화
 16 │         return true;
 17 │     }
 18 │     return false;
 20 │ }
```

**해석** — 배경 지식 4. `platform.arch.smmu.base == 0`이면 SMMU 없는 보드라 스킵. VM별 디바이스 추가는 VM master가 F 단계에서.

### (d) shmem_init (shmem.c L37–49)

```c
 37 │ void shmem_init()
 38 │ {
 39*│     if (cpu_is_master()) {
 40*│         shmem_table_size = config.shmemlist_size;
 41*│         shmem_table = config.shmemlist;       // config 목록을 전역 테이블로
 42 │
 43 │         for (size_t i = 0; i < config.shmemlist_size; i++) {
 44*│             shmem_table[i].lock = SPINLOCK_INITVAL;
 45*│             shmem_table[i].cpu_masters = 0;   // 어느 VM master가 맵했나 추적용
 46 │         }
 47*│         shmem_alloc();                        // place_phys 아닌 shmem의 물리 페이지 할당
 48 │     }
 49 │ }
```

`shmem_alloc`(L13–24)은 배경 지식 5의 "크기만 정한 shmem"을 페이지 풀에서 할당해 `shmem->phys`를 확정한다.

### (e) remio_init (remio.c L309–325)

```c
309 │ void remio_init(void)
310 │ {
313 │     /** Only execute the Remote I/O initialization routine on the master CPU */
314*│     if (!cpu_is_master()) {
315*│         return;
316 │     }
318*│     objpool_init(&remio_device_pool);
319*│     objpool_init(&remio_request_pool);
320*│     list_init(&remio_device_list);
321 │
322 │     /** Create the Remote I/O devices based on the VM configuration */
323 │     for (size_t vm_id = 0; vm_id < config.vmlist_size; vm_id++) {
```

### (f) vm_assign 초기화 — VM 배정의 운동장 (vmm.c L135–140)

- `vm_assign[i].lock`: 다음 단계 `vmm_assign_vcpu`에서 **VM master 선점**(첫 합류자가 master)에 쓰는 스핀락.
- `root_sync`: 그 VM 소속 코어 수(`cpu_num`)짜리 배리어 토큰 — `vm_init`의 첫 배리어(vm.c L317)가 사용.
- 1명이 전부 초기화하고 L142 배리어로 publish. 안 하면 secondary가 쓰레기 lock을 잡거나 쓰레기 토큰에서 영구 대기.

---

## 왜 master만인가 — 이 단계 요약

| 작업 | 1명인 이유 |
|------|-----------|
| parange 확정·`vm_pt_dscr` 패치 | 전 VM 공통 규격 1개. 패치된 테이블을 전원이 읽으므로 1명이 고치고 publish |
| timer_freq 결정 | 출처 ③(system counter 조작)은 하드웨어 1벌, 값은 전원 공유 1개 |
| SMMU 초기화 | 보드 전역 하드웨어 1개 |
| shmem 테이블·물리 할당 | 전역 테이블 + 페이지 풀 접근 |
| remio 풀·디바이스 | 전역 오브젝트 풀·리스트 |
| vm_assign 초기화 | 다음 단계 전원이 쓰는 lock·토큰의 publish |
| (반대) HCR, VTCR, CNTFRQ 기록 | 코어별 EL2 레지스터라 전원 각자 |

## 이해 체크

1. parange를 "최솟값"으로 정하는 이유는? → 이기종 코어 간 vCPU가 같은 stage-2 규격을 쓰려면 모든 코어가 지원하는 크기여야 하므로.
2. `VTCR`과 `VTTBR`의 역할 차이는? → VTCR = 변환 규격(입력 크기·레벨·granule), VTTBR = 실제 루트 테이블 위치 + VMID. 규격이 먼저 확정돼야 VTCR을 쓸 수 있다.
3. SMMU 없이 DMA 디바이스를 VM에 pass-through하면? → 디바이스 DMA가 stage-2를 우회해 다른 VM/hyp 메모리를 읽고 쓸 수 있다(격리 붕괴).
4. shmem에서 `place_phys=false`인 경우 누가 물리주소를 정하나? → hyp master의 `shmem_alloc`이 페이지 풀에서 할당해 `shmem->phys` 확정. 각 VM master가 F 단계에서 자기 IPA에 맵.

---

← [5. interrupts](05-interrupts-gic.md) | [목차](README.md) | 다음 → [7. 마스터 모델 총정리](07-master-model-summary.md)
