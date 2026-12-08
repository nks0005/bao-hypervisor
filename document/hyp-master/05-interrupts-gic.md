# 5. interrupts_init — GICD 초기화 · maintenance/IPI IRQ 예약

← [4. platform/console](04-platform-console-uart.md) | [목차](README.md) | 다음 → [6. vmm 진입부](06-vmm-entry-smmu-shmem.md)

- **주체**: hyp master (전역 블록) + 전원 (코어별 블록)
- **하는 일**: GIC MMIO 맵 → distributor를 'known state'로 + enable → LR 개수 파악 → maintenance IRQ·IPI 예약 → (배리어) → 전원이 코어별 GICR/CPU 인터페이스
- **코드**: `src/arch/armv8/gic.c` L28–98, `gicv3.c` L23–26/97–103, `src/core/interrupts.c` L54–74/139–157

---

## 배경 지식 1 — 인터럽트 컨트롤러가 하는 일

보드에는 수십~수백 개의 인터럽트 선(IRQ)이 있고 코어는 여러 개다. 누군가는 ① 각 IRQ를 어느 코어에 배달할지, ② 동시에 울리면 우선순위가 뭔지, ③ 지금 받을지 말지(enable/mask)를 결정해야 한다. 그 일을 하는 전용 하드웨어가 ARM의 **GIC**(Generic Interrupt Controller).

GICv3의 부품 구성:

```
        SPI(디바이스 IRQ)들 ──┐
                              ▼
                    ┌───────────────────┐
                    │ GICD Distributor  │  보드에 1개 — 전역 설정
                    │ (그룹/enable/우선순위│  (IRQ 상태, 라우팅)
                    │  /라우팅 IROUTER)  │
                    └────────┬──────────┘
              ┌──────────────┼──────────────┐
              ▼              ▼              ▼
        ┌──────────┐   ┌──────────┐   ┌──────────┐
        │ GICR[0]  │   │ GICR[1]  │   │ GICR[N]  │  코어별 — Redistributor
        │(SGI/PPI) │   │(SGI/PPI) │   │(SGI/PPI) │  (SGI·PPI의 enable 등)
        └────┬─────┘   └────┬─────┘   └────┬─────┘
             ▼              ▼              ▼
        CPU interface  CPU interface  CPU interface  코어별 — IRQ 신호 수신,
        (ICC_* 레지스터)                      ack(IAR)/완료(EOIR) 처리
```

**"전역 1개 / 코어별 N개" 구조가 곧 master 분업과 1:1로 대응된다**: GICD는 master가, GICR·CPU 인터페이스는 전원이 각자 초기화한다.

## 배경 지식 2 — IRQ 번호대: SGI / PPI / SPI

| 종류 | 번호 | 배달 | 용도 |
|------|------|------|------|
| SGI | 0–15 | 코어→코어 (소프트웨어 발생) | **IPI** (Bao: SGI #1 = cpu 메시지) |
| PPI | 16–31 | 특정 코어 전용 | 코어별 타이머 등 |
| SPI | 32~ | 라우팅 대상 | 디바이스(UART, DMA…) — VM에 배정되는 IRQ는 전부 여기 |

## 배경 지식 3 — IRQ 상태 머신과 레지스터 역할

IRQ 하나는 `inactive → pending(울림 대기) → active(코어가 처리 중) → inactive`로 상태가 변한다. 코어가 `ICC_IAR` 읽기로 acknowledge하면 active가 되고, `ICC_EOIR` 쓰기(EOI)로 완료된다.

gicd_init이 만지는 레지스터들은 이 상태 머신의 초기값을 정한다:

| 레지스터 | 이름 | gicd_init에서의 설정 | 의미 |
|----------|------|----------------------|------|
| IGROUPR | Group | `~0U` (전부 1) | 전부 group 1(non-secure)로 |
| ICENABLER | Clear-Enable | `~0U` | 1을 쓰면 해당 IRQ **disable** → 전부 끔 |
| ICPENDR | Clear-Pending | `~0U` | 걸려있던 pending 전부 해소 |
| ICACTIVER | Clear-Active | `~0U` | active 상태 전부 해소 |
| IPRIORITYR | Priority | `~0U` | 전부 최저 우선순위로 |
| IROUTER | Routing (v3) | `INV` | 라우팅 없음(무효)으로 — 나중에 VM 배정 시 실제 코어로 채움 |
| CTLR | Control | `ARE_NS \| ENA` | affinity routing enable + distributor enable |

"known state로 가져온다"는 것 = **전부 끄고, 대기 상태를 해소하고, 라우팅을 비운 뒤에 마지막으로 distributor를 켠다**. 리셋/이전 부트의 잔재가 남아있을 수 있어서, 알 수 없는 상태의 IRQ가 갑자기 코어로 날아오는 사고를 막는 절차.

> GICv2와의 차이: v2는 SPI 타깃을 `ITARGETSR`(코어 비트마스크)로 정하고 CPU 인터페이스를 MMIO로 접근. v3는 `IROUTER`(MPIDR affinity 값) + affinity routing + CPU 인터페이스를 **시스템 레지스터(ICC_\*)** 로 접근.

## 배경 지식 4 — 시스템 레지스터 인터페이스(ICC)와 SRE

GICv3의 CPU 인터페이스는 MMIO가 아니라 `ICC_IAR_EL1`, `ICC_EOIR_EL1` 같은 **시스템 레지스터**다(mrs/msr로 접근 — 코어마다 자기 창구라 주소 공유 문제가 없다). 이 경로를 쓰려면 각 코어가 `ICC_SRE_EL2`의 enable 비트를 켜야 한다 — 그래서 gic_init L83은 if 밖(전원 실행)이다.

이 레포의 비트 정의(`arch/armv8/inc/arch/gic.h`): `ICC_SRE_SRE_BIT = 0x1`(시스템 레지스터 접근 enable), `ICC_SRE_ENB_BIT = 0x8`.

## 배경 지식 5 — List Register와 maintenance IRQ: VGIC와의 연결

하이퍼바이저는 게스트에게 **가상 IRQ**(vIRQ)를 주입해야 한다. GICv3는 이걸 하드웨어가 돕는다: EL2의 **List Register**(ICH_LR_EL2, 복수 개)에 "이 VM에 이 vIRQ"를 적어두면, 게스트로 내려간(eret) 뒤 그 vIRQ가 게스트에게 실제 인터럽트처럼 보인다.

- LR 개수는 구현체마다 다름 → `ICH_VTR_EL2.ListRegs` 필드로 판독(`gich_num_lrs`, 실제 개수 = 필드값+1).
- LR이 모자라면(주입할 vIRQ가 LR보다 많으면) 빈 LR이 생길 때를 기다려야 하고, EOI 타이밍 관리도 필요 — 이런 이벤트를 hyp에게 알려주는 인터럽트가 **maintenance IRQ**. gicd_init 마지막에서 이 IRQ 번호를 예약하고 핸들러(`gic_maintenance_handler`, VGIC 쪽)를 등록한다.
- 참고: 이 레포는 `ICC_CTLR_EOIMode = 1`(gicv3.c L36) — EOI를 우선순위 하강과 비활성화 두 단계로 분리하는 모드로, VGIC의 물리 DIR 처리와 연결된다.

## 배경 지식 6 — IRQ 소유권 모델: 누가 어떤 IRQ를 받나

Bao는 부팅 때 IRQ를 정적으로 나눈다:

```
global_interrupt_bitmap  ── 전역 비트맵: 이 IRQ는 이미 주인 있음
interrupt_handlers[]     ── hyp 전용 IRQ의 핸들러 테이블 (maintenance, IPI…)
vm->interrupt_bitmap     ── VM별 소유 IRQ (F 단계에서 master가 등록)
```

런타임 분기(interrupts.c L99–116):

```
물리 IRQ 발생 → 이 VM 소유? ──yes──► vgic에 vIRQ로 주입 (FORWARD_TO_VM)
                 │no
                 ▼
        hyp 등록 핸들러 있음? ──yes──► 핸들러 실행 (HANDLED_BY_HYP)
                 │no
                 ▼
              ERROR (미등록 IRQ)
```

`interrupts_reserve`는 이 소유권을 등록하는 함수로, 비트맵 마킹 + 핸들러 테이블 기록을 **스핀락 안에서** 한다(전역 자료구조 1벌).

---

## 실제 코드

### (a) gic_init 골격 (gic.c L79–98)

```c
 79 │ void gic_init(void)
 80 │ {
 81 │     if (GIC_VERSION == GICV3) {
 83*│         sysreg_icc_sre_el2_write(ICC_SRE_SRE_BIT | ICC_SRE_ENB_BIT);   // 전원: ICC 경로 활성화
 84 │         ISB();
 85 │     }
 86 │
 87*│     if (cpu_is_master()) {
 88*│         gic_map_mmio();        // GICD/GICR 맵 + 전역 포인터
 89*│         gicd_init();           // distributor known state + enable
 90*│         NUM_LRS = gich_num_lrs();   // LR 개수 판독
 91 │     }
 92 │
 93*│     cpu_sync_and_clear_msgs(&cpu_glb_sync);   // ← 배리어: GICD/포인터/NUM_LRS publish
 94 │
 95*│     gic_cpu_init();            // 전원: 코어별 GICR·CPU 인터페이스
 96 │
 97*│     interrupts_cpu_enable(gic_maintenance_id, true);
 98 │ }
```

**해석**

- **L83(전원)**: 배경 지식 4. 코어별 레지스터라 if 밖.
- **L87–90(master)**: 배경 지식 1의 "전역 1개" 부품 + LR 정보.
- **L93**: master가 쓴 전역 포인터(`gicd`/`gicr`)와 `NUM_LRS`를 전원에게 publish — 이후 `gic_cpu_init`이 `gicr` 포인터를 쓰므로 반드시 사이에 배리어 필요.
- **L95(전원)**: 배경 지식 1의 "코어별" 부품.

### (b) gic_map_mmio (gicv3.c L97–103)

```c
 97 │ void gic_map_mmio()
 98 │ {
 99*│     gicd = (void*)mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA,
100 │         platform.arch.gic.gicd_addr, NUM_PAGES(sizeof(struct gicd_hw)));
101*│     gicr = (void*)mem_alloc_map_dev(&cpu()->as, SEC_HYP_GLOBAL, INVALID_VA,
102 │         platform.arch.gic.gicr_addr, NUM_PAGES(sizeof(struct gicr_hw) * PLAT_CPU_NUM));
103 │ }
```

**해석** — GICD/GICR MMIO를 device memory로 맵핑(파일 4 배경 지식 1)해 **전역 포인터**에 저장. `gicr`는 코어 수만큼 연속된 창.

### (c) gicd_init — known state + enable (gic.c L28–75)

```c
 28 │ static void gicd_init(void)
 29 │ {
 30 │     size_t int_num = gic_num_irqs();       // GICD_TYPER에서 라인 수 판독
 31 │
 32 │     /* Bring distributor to known state */
 33 │     for (size_t i = GIC_NUM_PRIVINT_REGS; i < GIC_NUM_INT_REGS(int_num); i++) {
 37*│         gicd->IGROUPR[i] = ~0U;            // 전부 group 1
 38*│         gicd->ICENABLER[i] = ~0U;          // 전부 disable
 39*│         gicd->ICPENDR[i] = ~0U;            // pending 해소
 40*│         gicd->ICACTIVER[i] = ~0U;          // active 해소
 41 │     }
 42 │
 43 │     /* All interrupts have lowest priority possible by default */
 44 │     for (...) {
 45*│         gicd->IPRIORITYR[i] = ~0U;         // 전부 최저 우선순위
 46 │     }
...
 56 │     } else {                                // GICv3
 57 │         for (size_t i = GIC_CPU_PRIV; i < GIC_MAX_INTERUPTS; i++) {
 58*│             gicd->IROUTER[i] = GICD_IROUTER_INV;   // 라우팅 무효화
 59 │         }
 61 │         /* Enable distributor and affinity routing */
 62*│         gicd->CTLR |= GICD_CTLR_ARE_NS_BIT | GICD_CTLR_ENA_BIT;
 63 │     }
...
 69 │     /* LR spill/EOI 등 → maintenance IRQ. 핸들러: gic_maintenance_handler (vgic.c) */
 70*│     gic_maintenance_id =
 71 │         interrupts_reserve(platform.arch.gic.maintenance_id, gic_maintenance_handler);
 72 │     if (gic_maintenance_id == INVALID_IRQID) {
 73 │         ERROR("Failed to reserve GIC maintenance interrupt\n");
 74 │     }
 75 │ }
```

**해석** — 배경 지식 3의 표 그대로. 마지막 L70–71이 배경 지식 5의 maintenance IRQ 등록(배경 지식 6의 `interrupts_reserve` 사용). 이 레포의 비트값: `ARE_NS_BIT = 0x10`, `ENA_BIT = 0x2`.

### (d) LR 개수 판독 (gicv3.c L23–26)

```c
 23 │ size_t gich_num_lrs(void)
 24 │ {
 25*│     return ((sysreg_ich_vtr_el2_read() & ICH_VTR_MSK) >> ICH_VTR_OFF) + 1;
 26 │ }
```

`ICH_VTR_EL2.ListRegs` 필드 + 1 = 실제 LR 개수 → 전역 `NUM_LRS`. VGIC가 vIRQ 주입·spill을 관리할 때의 상한이라, master가 읽어 전원과 공유.

### (e) IPI 예약 (interrupts.c L54–63) + enable (L67–74)

```c
 54 │ __attribute__((weak)) void interrupts_arch_ipi_init(void)
 55 │ {
 56*│     if (cpu_is_master()) {
 57*│         interrupts_ipi_id = interrupts_reserve(IPI_CPU_MSG, (irq_handler_t)cpu_msg_handler);
...
 67 │ void interrupts_init(void)
 68 │ {
 69 │     interrupts_arch_init();        // = gic_init (위)
 71 │     interrupts_arch_ipi_init();    // = 위의 IPI 예약
 73*│     cpu_sync_barrier(&cpu_glb_sync);
 74*│     interrupts_cpu_enable(interrupts_ipi_id, true);   // 전원이 각자 SGI #1 enable
 75 │ }
```

`IPI_CPU_MSG = 1`(armv8) → **SGI #1**을 cpu 메시지용으로 예약. 예약(전역 테이블 수정)은 master가, 자기 코어에서의 enable은 전원이.

### (f) 소유권 등록 함수 (interrupts.c L139–157)

```c
139 │ irqid_t interrupts_reserve(irqid_t pint_id, irq_handler_t handler)
140 │ {
142*│     spin_lock(&irq_reserve_lock);
143 │     if ((pint_id < MAX_INTERRUPT_LINES) && !interrupt_assigned(pint_id)) {
144*│         bitmap_set(global_interrupt_bitmap, pint_id);
146*│         irqid_t tmp_id = interrupts_arch_reserve(pint_id);
148*│             interrupt_handlers[int_id] = handler;
...
153*│     spin_unlock(&irq_reserve_lock);
```

배경 지식 6의 구현 — 비트맵 중복 체크 + 핸들러 등록을 스핀락으로 원자화.

---

## 왜 master만인가 — 이 단계 요약

| 작업 | 1명인 이유 |
|------|-----------|
| GICD 맵·초기화 | Distributor는 보드에 1개. 여럿이 리셋·enable하면 상태 경합 |
| `NUM_LRS` 판독 | 전원이 공유하는 전역값 1개 |
| maintenance/IPI 예약 | `interrupt_handlers[]`·`global_interrupt_bitmap` 전역 1벌 |
| 반대로 전원: SRE, GICR/CPU 인터페이스, IRQ enable | 코어별 하드웨어/레지스터라 각자 해야 함 |

## 이해 체크

1. gicd_init에서 enable(CTLR)을 맨 마지막에 켜는 이유는? → 알 수 없는 상태의 IRQ가 정리(disable/clear/라우팅 무효화)되기 전에 distributor가 동작하면 유령 인터럽트가 날아올 수 있음.
2. L93 배리어가 없으면 어떤 사고가 나나? → secondary가 `gicd`/`gicr` 포인터가 쓰이기 전에 `gic_cpu_init`에서 그 포인터를 역참조해 널/쓰레기 접근.
3. IPI는 왜 SPI가 아니라 SGI인가? → SGI는 소프트웨어가 특정 코어를 지목해 발생시키는 인터럽트라 코어 간 신호 전용. SPI는 외부 디바이스 선.
4. maintenance IRQ의 역할은? → VGIC의 List Register 부족(spill)·EOI 등 하드웨어 가상화 이벤트를 hyp에 알리는 통로.

---

← [4. platform/console](04-platform-console-uart.md) | [목차](README.md) | 다음 → [6. vmm_init 진입부](06-vmm-entry-smmu-shmem.md)
