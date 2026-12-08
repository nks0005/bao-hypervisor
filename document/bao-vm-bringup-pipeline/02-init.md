# 2. init: cpu / mem / gic …

← [1. boot](01-boot-cpu-master.md) | [목차](README.md) | 다음 → [3. vmm](03-vmm-affinity-alloc.md)

- **주체**: hyp BSP
- **요약**: 하이퍼바이저 자신의 서브시스템을 고정 순서로 초기화
- **왜 필요한가**: VM을 만들기 전에 EL2가 자기 메모리·콘솔·인터럽트를 쓸 수 있어야 하고, GIC 물리 컨트롤러가 먼저 살아 있어야 나중에 VM용 VGIC를 붙일 수 있음.

**개념 보충**

- init.c의 호출 순서 = 의존 순서: cpu(자기 구조체) → mem(페이지 풀) → platform/console(로그) → interrupts(GIC) → vmm(VM 세계).
- 아래 3개 블록은 `cpu_init` / `mem_init` / `gic_init`의 실제 내용. 'master만' 구간과 '전원' 구간이 번갈아 나오고, 경계마다 `cpu_glb_sync` 배리어.

## `src/core/init.c` (L16–41)

```c
 16 │ void init(cpuid_t cpu_id)
 17 │ {
 18 │     /**
 19 │      * These initializations must be executed first and in fixed order.
 20 │      */
 21 │
 22*│     cpu_init(cpu_id);
 23*│     mem_init();
 24 │
 25 │     /* -------------------------------------------------------------- */
 26 │
 27*│     platform_init();
 28 │
 29 │     console_init();
 30 │
 31*│     if (cpu_is_master()) {
 32 │         console_printk("Bao Hypervisor %s (%s - %s)\n\r", BAO_VERSION, __DATE__, __TIME__);
 33 │     }
 34 │
 35*│     interrupts_init();
 36 │
 37*│     vmm_init();
 38 │
 39 │     /* Should never reach here */
 40 │     while (1) { }
 41 │ }
```

**해석**

- **L22–23** — 순서 고정: `cpu_init`(코어 구조체·메시지 큐) → `mem_init`(hyp 페이지테이블·페이지 풀).
- **L31–33** — 배너 출력조차 `cpu_is_master()`만. boot.S에서 정한 그 코어.
- **L35** — `interrupts_init` → `gic_init` → 물리 GICD(master) + 코어별 GICR/GICC.
- **L37** — `vmm_init` 진입 후 이 함수로 돌아오지 않음 — 내부에서 `vm_init` → `vcpu_run`까지 감.
- **L40** — 여기 도달하면 설정 오류(배정될 VM이 없는데 살아남은 경우 등).

## `src/core/cpu.c` — cpu_init (L23–44)

```c
 23 │ void cpu_init(cpuid_t cpu_id)
 24 │ {
 25*│     cpu()->id = cpu_id;
 26 │     cpu()->handling_msgs = false;
 27 │     cpu()->interface = cpu_if(cpu()->id);
 28 │
 29 │     cpu_arch_init(cpu_id, img_addr);
 30 │
 31*│     CQ_INIT(cpu()->interface, msgs);
 32 │
 33*│     if (cpu_is_master()) {
 34*│         cpu_sync_init(&cpu_glb_sync, platform.cpu_num);
 35 │
 36 │         ipi_cpumsg_handler_num =
 37 │             (size_t)(_ipi_cpumsg_handlers_id_end - _ipi_cpumsg_handlers_id_start);
 38 │         for (size_t i = 0; i < ipi_cpumsg_handler_num; i++) {
 39 │             ((size_t*)_ipi_cpumsg_handlers_id_start)[i] = i;
 40 │         }
 41 │     }
 42 │
 43*│     cpu_sync_barrier(&cpu_glb_sync);
 44 │ }
```

**해석**

- **L25–27** — tpidr_el2가 가리키는 per-cpu `struct cpu`에 id·인터페이스 기록. 이후 `cpu()` 매크로로 어디서든 접근.
- **L31** — 코어별 메시지 큐 초기화 — PSCI wake·VGIC IPI의 받는 편지함.
- **L33–41** — 전역 배리어 토큰(`cpu_glb_sync`) + IPI 핸들러 테이블 초기화는 master만.
- **L43** — init 단계 첫 전역 배리어: 전원의 `cpu_init` 완료 후에야 다음으로.

## `src/core/mem.c` — mem_init (L564–606)

```c
564 │ void mem_init(void)
565 │ {
566*│     mem_prot_init();
567 │
568 │     static struct mem_region* root_mem_region = NULL;
569 │
570*│     if (cpu_is_master()) {
571 │         cache_enumerate();
572 │
573*│         if (!mem_setup_root_pool(&root_mem_region)) {
574 │             ERROR("couldn't not initialize root pool\n");
575 │         }
576 │
577 │         /* Insert root pool in pool list */
578 │         list_init(&page_pool_list);
579 │         list_push(&page_pool_list, &(root_mem_region->page_pool.node));
580 │
581*│         config_init();
582 │
583*│         mem_init_reserved();
584 │
585 │         mem_reserve_physical_memory(&root_mem_region->page_pool);
586 │     }
587 │
588*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);
589 │
590 │     if (!all_clrs(config.hyp.colors)) {
591 │         mem_color_hypervisor(img_addr, root_mem_region);
592 │     }
593 │
594 │     if (cpu_is_master()) {
595*│         if (!mem_create_ppools(root_mem_region)) {
596 │             ERROR("couldn't create additional page pools\n");
597 │         }
598 │
599 │         if (!mem_check_reserved()) {
600 │             ERROR("Failed to reserved static allocated memory\n");
601 │         }
602 │     }
603 │
604 │     /* Wait for master core to initialize memory management */
605*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);
606 │ }
```

**해석**

- **L566** — `mem_prot_init`: 코어별 hyp 주소공간(AS_HYP) 생성 — 전원 실행. 이게 있어야 각 코어가 VA로 메모리를 씀.
- **L570–585** — master만: 캐시 탐색 → 루트 페이지 풀 구성 → config 로딩(`config_init`) → hyp 이미지·VM 이미지·cpu private 등 예약 영역을 풀에서 제외.
- **L588** — 전역 배리어 — 이 아래부터 전원이 페이지 풀을 쓰므로, 풀 완성 전 진행 금지.
- **L594–602** — 캐시 컬러 파티션이 설정돼 있으면 추가 풀 생성 + 예약 영역 검증.
- **L605** — 주석 그대로 'master의 메모리 관리 초기화 대기'용 두 번째 배리어. 여기까지 오면 `mem_alloc_page`를 어디서든 쓸 수 있음.

## `src/arch/armv8/gic.c` — gic_init (L79–98)

```c
 79 │ void gic_init(void)
 80 │ {
 81 │     if (GIC_VERSION == GICV3) {
 82 │         /* GICv3 CPU interface를 시스템 레지스터(ICC_*)로 사용 */
 83*│         sysreg_icc_sre_el2_write(ICC_SRE_SRE_BIT | ICC_SRE_ENB_BIT);
 84 │         ISB();
 85 │     }
 86 │
 87*│     if (cpu_is_master()) {
 88*│         gic_map_mmio();
 89*│         gicd_init();
 90*│         NUM_LRS = gich_num_lrs();
 91 │     }
 92 │
 93*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);
 94 │
 95*│     gic_cpu_init();
 96 │
 97*│     interrupts_cpu_enable(gic_maintenance_id, true);
 98 │ }
```

**해석**

- **L83** — GICv3는 CPU 인터페이스를 MMIO가 아니라 `ICC_*` 시스템 레지스터로 제어. EL2용 SRE 활성화.
- **L87–90** — GICD(전역 distributor) 초기화·LR(List Register) 개수 파악은 보드에 하나뿐이라 master만.
- **L93** — GICD 준비 완료를 전원에게 전파하는 배리어.
- **L95** — `gic_cpu_init`: 코어별 GICR(redistributor)·CPU 인터페이스 활성화 — 전원 실행.
- **L97** — maintenance IRQ enable: VGIC의 LR 부족(spill)·EOI 통지용. E 단계의 VGIC가 런타임에 이걸 사용.

---

← [1. boot](01-boot-cpu-master.md) | [목차](README.md) | 다음 → [3. vmm](03-vmm-affinity-alloc.md)
