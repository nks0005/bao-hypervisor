# 9. E — vm_arch_init (VTTBR / VGIC)

← [8. D vm_mem_prot_init](08-d-vm-mem-prot-init.md) | [목차](README.md) | 다음 → [10. F regions/dev/ipc](10-f-regions-dev-ipc.md)

- **주체**: 해당 VM 소속 전원
- **요약**: 전원: VTTBR 로드 / master: VGIC 조립 + 에뮬 핸들러 등록
- **왜 필요한가**: eret 이후 게스트의 모든 load/store는 즉시 stage-2를 타므로 VTTBR이 진입 전에 켜져 있어야 하고, GICD IPA는 맵지 않고 abort→에뮬로 처리하므로 핸들러 등록이 필수.
- **동기화**: L19의 `cpu_sync_and_clear_msgs` — VGIC 관련 cpu 메시지 처리 + 배리어 겸용.

> **코드 포인트**: VTTBR은 코어별 EL2 레지스터라 소속 전원이 각자 써야 함(L14는 if 밖). VGIC 상태는 VM당 하나라 master만(L16–17).

**개념 보충**

- 가상 GIC = '가짜 레지스터 파일'이 아니라 상태 구조체 + 핸들러 모음. 게스트가 GICD를 쓰면 구조체 필드가 바뀌고, 물리 IRQ가 오면 그 상태를 보고 어느 vCPU의 LR에 넣을지 결정.
- F 단계에서 GICD/GICR IPA를 맵하지 않기 때문에, 게스트의 GIC 접근은 전부 stage-2 abort → 여기서 등록한 핸들러로 오는 구조.

## `src/arch/armv8/vm.c` (L12–20)

```c
12 │ void vm_arch_init(struct vm* vm, const struct vm_config* vm_config)
13 │ {
14*│     vm_arch_profile_init(vm);
15 │
16*│     if (vm->master == cpu()->id) {
17*│         vgic_init(vm, &vm_config->platform.arch.gic);
18 │     }
19*│     cpu_sync_and_clear_msgs(&vm->sync);
20 │ }
```

**해석**

- **L14** — 전원 실행 — 아래 블록(armv8-a)에서 VTTBR을 실제로 씀.
- **L16–17** — VM master만 VGIC 조립: 가상 GICD 상태 + GICD MMIO 구간을 A에서 만든 `emul_mem_list`에 등록.

## `src/arch/armv8/armv8-a/vm.c` — vm_arch_profile_init (L11–19)

```c
11 │ void vm_arch_profile_init(struct vm* vm)
12 │ {
13 │     paddr_t root_pt_pa;
14*│     mem_translate(&cpu()->as, (vaddr_t)vm->as.pt.root, &root_pt_pa);
15*│     sysreg_vttbr_el2_write((((uint64_t)vm->id << VTTBR_VMID_OFF) & VTTBR_VMID_MSK) |
16*│         (root_pt_pa & ~VTTBR_VMID_MSK));
17 │
18*│     ISB(); // make sure vmid is commited befor tlbi
19*│     tlb_vm_inv_all(vm->id);
20 │ }
```

**해석**

- **L14** — D에서 만든 루트 PT의 가상주소 → hyp AS로 물리주소 역산.
- **L15–16** — `VTTBR_EL2 = VMID(48–55bit) | 루트 PT 물리주소`. 이 순간부터 이 코어의 stage-2가 이 VM의 테이블을 가리킴.
- **L18–19** — VMID 커밋 후 이 VM의 TLB 엔트리 전부 invalidate (주석의 오타 commited/befor는 원문 그대로).

## `src/arch/armv8/vgicv3.c` — vgic_init: GICD 상태 (L355–365)

```c
355 │ void vgic_init(struct vm* vm, const struct vgic_dscrp* vgic_dscrp)
356 │ {
357 │     vm->arch.vgicr_addr = vgic_dscrp->gicr_addr;
358 │     vm->arch.vgicd.CTLR = 0;
359 │     size_t vtyper_itln = vgic_get_itln(vgic_dscrp);
360*│     vm->arch.vgicd.int_num = 32 * (vtyper_itln + 1);
361*│     vm->arch.vgicd.TYPER = (uint32_t)(((vtyper_itln << GICD_TYPER_ITLN_OFF) & GICD_TYPER_ITLN_MSK) |
362 │         (((vm->cpu_num - 1) << GICD_TYPER_CPUNUM_OFF) & GICD_TYPER_CPUNUM_MSK) |
363 │         (((10 - 1) << GICD_TYPER_IDBITS_OFF) & GICD_TYPER_IDBITS_MSK));
364*│     vm->arch.vgicd.IIDR = gicd->IIDR;
365 │     vm->arch.vgicd.lock = SPINLOCK_INITVAL;
```

**해석**

- **L360** — 가상 GICD의 IRQ 라인 수(32 배수). `vtyper_itln`은 config의 gic 정보에서 계산.
- **L361–363** — TYPER: 게스트가 GICD를 probe할 때 읽는 값. CPUNUM 필드에 `vm->cpu_num - 1`이 들어가서 게스트는 '이 GIC에 CPU가 N개'라고 인식.
- **L364** — IIDR(구현자 ID)은 실제 하드웨어 값 복사 — 게스트 드라이버가 '진짜 GIC'이라고 믿게 하는 장치.

## `src/arch/armv8/vgicv3.c` — vgic_init: 에뮬 핸들러 등록 (L389–419)

```c
389 │     /* 게스트 GICD 주소 → vgicd_emul_handler (ISENABLER/IROUTER 등) */
390*│     vm->arch.vgicd_emul = (struct emul_mem){ .va_base = vgic_dscrp->gicd_addr,
391 │         .size = ALIGN(sizeof(struct gicd_hw), PAGE_SIZE),
392*│         .handler = vgicd_emul_handler };
393*│     vm_emul_add_mem(vm, &vm->arch.vgicd_emul);
394 │
395 │     for (vcpuid_t vcpuid = 0; vcpuid < vm->cpu_num; vcpuid++) {
396 │         struct vcpu* vcpu = vm_get_vcpu(vm, vcpuid);
397 │         uint64_t typer = (uint64_t)vcpu->id << GICR_TYPER_PRCNUM_OFF;
398 │         typer |= ((uint64_t)vcpu->arch.vmpidr & MPIDR_AFF_MSK) << GICR_TYPER_AFFVAL_OFF;
399 │         typer |= !!(vcpu->id == vcpu->vm->cpu_num - 1) ? (UINT64_C(1) << GICR_TYPER_LAST_OFF) : 0;
400 │         vcpu->arch.vgic_priv.vgicr.TYPER = typer;
401 │
402 │         vcpu->arch.vgic_priv.vgicr.IIDR = gicr[cpu()->id].IIDR;
403 │         vcpu->arch.vgic_priv.vgicr.lock = SPINLOCK_INITVAL;
404 │     }
405 │
406 │     /* per-vCPU GICR 창 (크기 = sizeof(gicr_hw) * cpu_num) */
407*│     vm->arch.vgicr_emul = (struct emul_mem){ .va_base = vgic_dscrp->gicr_addr,
408 │         .size = ALIGN(sizeof(struct gicr_hw), PAGE_SIZE) * vm->cpu_num,
409*│         .handler = vgicr_emul_handler };
410*│     vm_emul_add_mem(vm, &vm->arch.vgicr_emul);
411 │
412 │     /* SGI는 MMIO가 아니라 ICC_SGI1R 시스템 레지스터 trap */
413*│     vm->arch.icc_sgir_emul = (struct emul_reg){ .addr = SYSREG_ENC_ADDR(3, 0, 12, 11, 5),
414*│         .handler = vgic_icc_sgir_handler };
415*│     vm_emul_add_reg(vm, &vm->arch.icc_sgir_emul);
416 │
417 │     vm->arch.icc_sre_emul = (struct emul_reg){ .addr = SYSREG_ENC_ADDR(3, 0, 12, 12, 5),
418 │         .handler = vgic_icc_sre_handler };
419 │     vm_emul_add_reg(vm, &vm->arch.icc_sre_emul);
```

**해석**

- **L390–393** — 게스트 GICD 주소 구간 전체를 MMIO 에뮬로 등록 (A 단계의 `emul_mem_list`에 추가됨). F에서 이 주소를 맵지 않으므로 게스트 접근은 stage-2 abort → `vgicd_emul_handler`가 ISENABLER/IROUTER 등을 흉내.
- **L395–404** — vCPU마다 가상 GICR TYPER 구성: 자기 vmpidr + 마지막 vCPU엔 LAST 비트 (게스트가 GICR 범위를 순회할 때 끝을 아는 용도).
- **L407–410** — GICR 창도 에뮬. 크기 = cpu_num배 — vCPU마다 한 창씩.
- **L413–415** — SGI(코어 간 IPI)는 MMIO가 아니라 `ICC_SGI1R` 시스템 레지스터라 reg 에뮬로 등록. 시스템레지 접근이 trap되면 aborts의 sysreg 경로가 이 핸들러를 찾음.
- **L417–419** — `ICC_SRE`도 같은 방식으로 등록.

---

← [8. D vm_mem_prot_init](08-d-vm-mem-prot-init.md) | [목차](README.md) | 다음 → [10. F regions/dev/ipc](10-f-regions-dev-ipc.md)
