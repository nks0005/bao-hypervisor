# Bao bring-up 파이프라인 — 실제 코드로 따라가기

> **범위**: 리셋 → hyp 전역 초기화 → `vmm_init` → `vm_init`(단계 0~F) → `vcpu_run` → 게스트 부팅(PSCI)
>
> **표기 규칙**
> - 코드 블록 왼쪽 숫자 = **실제 파일의 라인 번호** (예: ` 92 │`)
> - 숫자 뒤 `*` = **핵심 라인** (예: ` 92*│`)
> - 모든 코드 스니펫은 리포지토리 **원문 그대로** (주석·오타 포함)
> - 코드 아래의 **해석** 목록이 라인별 설명

## 전체 흐름 한눈에

```
리셋 ─ boot.S(CPU_MASTER 확정)
     ─ init(): cpu_init / mem_init / platform / console / interrupts_init
     ─ vmm_init: affinity 배정 + vm/vcpu 블록 할당·설치
     ─ vm_init ─┬─ 0  allocation_init   (포인터 연결)
                ├─ A  vm_master_init    (master만: 메타/에뮬리스트/배리어)
                ├─ B  vm_cpu_init       (전원: vm->cpus 비트맵)
                ├─ C  vm_vcpu_init      (전원: vCPU 확정 + 리셋)
                ├─ D  vm_mem_prot_init  (master만: 빈 stage-2 AS)
                ├─ E  vm_arch_init      (전원: VTTBR / master: VGIC)
                └─ F  regions·dev·ipc·remio (master만: stage-2 채우기)
     ─ vcpu_run ─ eret ─ 게스트 BSP(vCPU0)
     ─ PSCI CPU_ON(SMC) ─ secondary vCPU 깨우기
```

## 단계별 문서

| # | 단계 | 주체 | 한 줄 요약 |
|---|------|------|-----------|
| 1 | [boot.S → CPU_MASTER](01-boot-cpu-master.md) | hyp BSP (cpu_is_master) | 보드 전체의 hyp 마스터(BSP) 1명을 정하는 어셈블리 |
| 2 | [init: cpu / mem / gic …](02-init.md) | hyp BSP | 하이퍼바이저 자신의 서브시스템을 고정 순서로 초기화 |
| 3 | [vmm: affinity 배정 + 할당](03-vmm-affinity-alloc.md) | 해당 VM 소속 전원 | config의 cpu_affinity로 소속 VM·역할 결정, vm+vcpu[] 블록 할당 |
| 4 | [0 allocation_init](04-vm-allocation-init.md) | 해당 VM 소속 전원 | 할당해 둔 연속 블록 안에서 vm / vcpus 포인터만 연결 |
| 5 | [A vm_master_init](05-a-vm-master-init.md) | VM master만 | VM 메타데이터·에뮬 리스트·배리어 토큰 초기화 |
| 6 | [B vm_cpu_init](06-b-vm-cpu-init.md) | 해당 VM 소속 전원 | vm->cpus 비트맵에 자기 물리 비트를 켬 |
| 7 | [C vm_vcpu_init](07-c-vm-vcpu-init.md) | 해당 VM 소속 전원 | vCPU ID 계산, vCPU↔pCPU 1:1 연결, 아키 초기화 + 리셋 |
| 8 | [D vm_mem_prot_init](08-d-vm-mem-prot-init.md) | VM master만 | stage-2용 빈 주소공간(AS) 생성 |
| 9 | [E vm_arch_init](09-e-vm-arch-init.md) | 해당 VM 소속 전원 | 전원: VTTBR 로드 / master: VGIC 조립 + 에뮬 핸들러 등록 |
| 10 | [F regions / dev / ipc / remio](10-f-regions-dev-ipc.md) | VM master만 | config의 regions/devs를 stage-2에 실제로 맵하고 IRQ 소유권 등록 |
| 11 | [vcpu_run → eret](11-vcpu-run-eret.md) | 해당 VM 소속 전원 | ON 상태 vCPU만 eret로 EL1 진입, 나머지는 powerdown |
| 12 | [게스트 BSP → PSCI secondary](12-guest-psci-secondary.md) | 게스트 OS | vCPU0가 부팅하고, PSCI CPU_ON(SMC)으로 secondary를 깨움 |

## Master 두 종류 (먼저 구분하고 가기)

| 이름 | 결정 시점 | 하는 일 예 |
|------|----------|-----------|
| `cpu_is_master()` / `CPU_MASTER` | boot.S (L118–119) | BSS 클리어, 배너 출력, vm_assign sync 초기화 |
| VM master (`vm->master`) | vmm_assign_vcpu 첫 합류 (vmm.c L34–40) | vm 메타, as_init, vgic_init, regions/dev/ipc 맵 |

같은 코어일 수도, 아닐 수도 있음. affinity에 따라 VM master가 CPU0이 아닐 수 있고, `cpu_is_master()`가 아닌 코어도 어떤 VM의 master는 될 수 있음.

> hyp master의 작업 전체를 코드와 함께 세분화한 심화 문서 → [부록. hyp master (CPU_MASTER) 전체 작업 상세](appendix-hyp-master.md)

## 부록 A. vm_init 전체 골격 (한눈에 보기)

`src/core/vm.c` L305–358 — 0~F 단계가 이 함수 하나의 if/배리어 흐름으로 짜여 있음.

```c
305 │ struct vm* vm_init(struct vm_allocation* vm_alloc, struct cpu_synctoken* vm_init_sync,
306 │     const struct vm_config* vm_config, bool master, vmid_t vm_id)
307 │ {
308*│     struct vm* vm = vm_allocation_init(vm_alloc);
309 │
310 │     /**
311 │      * Before anything else, initialize vm structure.
312 │      */
313 │     if (master) {
314*│         vm_master_init(vm, vm_config, vm_id);
315 │     }
316 │
317*│     cpu_sync_barrier(vm_init_sync);
318 │
319 │     /*
320 │      *  Initialize each core.
321 │      */
322*│     vm_cpu_init(vm);
323 │
324*│     cpu_sync_barrier(&vm->sync);
325 │
326 │     /*
327 │      *  Initialize each virtual core.
328 │      */
329*│     vm_vcpu_init(vm, vm_config);
330 │
331*│     cpu_sync_barrier(&vm->sync);
332 │
333 │     if (master) {
334*│         vm_mem_prot_init(vm, vm_config);
335 │     }
336 │
337*│     cpu_sync_barrier(&vm->sync);
338 │
339 │     /**
340 │      * Perform architecture dependent initializations. This includes, for example, setting the page
341 │      * table pointer and other virtualization extensions specifics.
342 │      */
343*│     vm_arch_init(vm, vm_config);
344 │
345 │     /**
346 │      * Create the VM's address space according to configuration and where its image was loaded.
347 │      */
348 │     if (master) {
349*│         vm_init_mem_regions(vm, vm_config);
350*│         vm_init_dev(vm, vm_config);
351*│         vm_init_ipc(vm, vm_config);
352*│         vm_init_remio(vm, vm_config);
353 │     }
354 │
355*│     cpu_sync_and_clear_msgs(&vm->sync);
356 │
357 │     return vm;
358 │ }
```

**해석**

- **L313–317** — A(메타)는 master만 → VM 전원이 root 배리어에서 합류.
- **L322–331** — B(비트맵) → C(vCPU)는 전원이 각자 실행, 사이에 배리어 2개.
- **L333–337** — D(AS 생성)는 master만. 완료 전엔 아무도 E로 못 감.
- **L343** — E(VTTBR/VGIC)는 전원 실행, 그 안에서 VGIC만 master.
- **L348–353** — F(맵 채우기)는 master만.
- **L355** — 마지막 동기화 + 메시지 처리 후 return → vmm이 `vcpu_run` 호출.

## 출처 파일

| 파일 | 다룬 내용 |
|------|----------|
| `src/arch/armv8/aarch64/boot.S` | CPU_MASTER 확정 |
| `src/core/init.c` | hyp 전역 초기화 순서 |
| `src/core/cpu.c` | cpu_init, standby/powerdown |
| `src/core/mem.c` | mem_init (페이지 풀) |
| `src/arch/armv8/gic.c` | gic_init |
| `src/core/vmm.c` | affinity 배정, vm/vcpu 블록 할당·설치 |
| `src/core/vm.c` | vm_init 전체(0~F), vcpu_run |
| `src/core/inc/cpu.h` | cpu_is_master, cpu_sync 배리어 |
| `src/core/mmu/vm.c`, `src/core/mmu/mem.c` | vm_mem_prot_init, as_init |
| `src/arch/armv8/vm.c`, `armv8-a/vm.c` | vCPU 아키 초기화, VTTBR |
| `src/arch/armv8/vgicv3.c` | VGIC 조립·에뮬 등록 |
| `src/arch/armv8/aarch64/exceptions.S` | vcpu_arch_entry (eret) |
| `src/arch/armv8/psci.c` | PSCI CPU_ON 처리 |

> 모든 스니펫은 원문 그대로이며, 라인 번호는 작성 시점 소스 기준.
