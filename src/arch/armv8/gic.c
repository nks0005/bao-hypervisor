/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <arch/gic.h>

#if (GIC_VERSION == GICV2)
#include <arch/gicv2.h>
#elif (GIC_VERSION == GICV3)
#include <arch/gicv3.h>
#else
#error "unknown GIV version " GIC_VERSION
#endif

#include <interrupts.h>
#include <cpu.h>
#include <spinlock.h>
#include <platform.h>
#include <fences.h>

volatile struct gicd_hw* gicd;
spinlock_t gicd_lock;

static irqid_t gic_maintenance_id;

static void gicd_init(void)
{
    size_t int_num = gic_num_irqs();

    /* Bring distributor to known state */
    for (size_t i = GIC_NUM_PRIVINT_REGS; i < GIC_NUM_INT_REGS(int_num); i++) {
        /**
         * Make sure all interrupts are not enabled, non pending, non active.
         */
        gicd->IGROUPR[i] = ~0U;
        gicd->ICENABLER[i] = ~0U;
        gicd->ICPENDR[i] = ~0U;
        gicd->ICACTIVER[i] = ~0U;
    }

    /* All interrupts have lowest priority possible by default */
    for (size_t i = GIC_NUM_PRIO_REGS(GIC_CPU_PRIV); i < GIC_NUM_PRIO_REGS(int_num); i++) {
        gicd->IPRIORITYR[i] = ~0U;
    }

    if (GIC_VERSION == GICV2) {
        /* No CPU targets for any interrupt by default */
        for (size_t i = GIC_NUM_TARGET_REGS(GIC_CPU_PRIV); i < GIC_NUM_TARGET_REGS(int_num); i++) {
            gicd->ITARGETSR[i] = 0;
        }

        /* Enable distributor */
        gicd->CTLR |= GICD_CTLR_EN_BIT;

    } else {
        for (size_t i = GIC_CPU_PRIV; i < GIC_MAX_INTERUPTS; i++) {
            gicd->IROUTER[i] = GICD_IROUTER_INV;
        }

        /* Enable distributor and affinity routing */
        gicd->CTLR |= GICD_CTLR_ARE_NS_BIT | GICD_CTLR_ENA_BIT;
    }

    /* ICFGR are platform dependent, lets leave them as is */

    /* No need to setup gicd->NSACR as all interrupts are  setup to group 1 */

    /* LR spill/EOI 등 → maintenance IRQ. 핸들러: gic_maintenance_handler (vgic.c) */
    gic_maintenance_id =
        interrupts_reserve(platform.arch.gic.maintenance_id, gic_maintenance_handler);
    if (gic_maintenance_id == INVALID_IRQID) {
        ERROR("Failed to reserve GIC maintenance interrupt\n");
    }
}

void gic_map_mmio(void);

void gic_init(void)
{
    if (GIC_VERSION == GICV3) {
        /* GICv3 CPU interface를 시스템 레지스터(ICC_*)로 사용 */
        sysreg_icc_sre_el2_write(ICC_SRE_SRE_BIT | ICC_SRE_ENB_BIT);
        ISB();
    }

    if (cpu_is_master()) {
        gic_map_mmio();
        gicd_init();
        NUM_LRS = gich_num_lrs();
    }

    cpu_sync_and_clear_msgs(&cpu_glb_sync);

    gic_cpu_init();

    interrupts_cpu_enable(gic_maintenance_id, true);
}

/*
 * 물리 IRQ 허브. 이전: exceptions.S lower_el_aarch64_irq (VM_EXIT 후)
 * 다음: interrupts_handle → (게스트면) vgic_inject_hw / 끝나면 vcpu_arch_entry
 *
 * GICv3에서 gicc_* 는 ICC_IAR1 / EOIR1 / DIR 래퍼 (gicv3.h).
 */
void gic_handle()
{
    /* 물리 ACK. 여기서 읽힌 id로 게스트/hyp 소유를 가른다. */
    uint32_t ack = gicc_iar();
    irqid_t id = bit32_extract(ack, GICC_IAR_ID_OFF, GICC_IAR_ID_LEN);

    if (id < GIC_FIRST_SPECIAL_INTID) {
        /* VM bitmap이면 FORWARD_TO_VM, hyp reserve면 HANDLED_BY_HYP */
        enum irq_res res = interrupts_handle(id);
        /* 물리 priority drop. 게스트 forward여도 EOI는 한다. */
        gicc_eoir(ack);
        if (res == HANDLED_BY_HYP) {
            /* hyp가 직접 처리한 경우만 물리 deactivate.
             * 게스트로 넘긴 IRQ는 HW-linked LR + 게스트 EOI가 마무리. */
            gicc_dir(ack);
        }
    }
}

uint8_t gicd_get_prio(irqid_t int_id)
{
    size_t reg_ind = GIC_PRIO_REG(int_id);
    size_t off = GIC_PRIO_OFF(int_id);

    uint8_t prio = (uint8_t)((gicd->IPRIORITYR[reg_ind] >> off) & BIT32_MASK(off, GIC_PRIO_BITS));

    return prio;
}

void gicd_set_icfgr(irqid_t int_id, uint8_t cfg)
{
    size_t reg_ind = (int_id * GIC_CONFIG_BITS) / (sizeof(uint32_t) * 8);
    size_t off = (int_id * GIC_CONFIG_BITS) % (sizeof(uint32_t) * 8);
    uint32_t mask = ((1U << GIC_CONFIG_BITS) - 1) << off;

    spin_lock(&gicd_lock);

    gicd->ICFGR[reg_ind] = (gicd->ICFGR[reg_ind] & ~mask) | ((((uint32_t)cfg) << off) & mask);

    spin_unlock(&gicd_lock);
}

void gicd_set_prio(irqid_t int_id, uint8_t prio)
{
    size_t reg_ind = GIC_PRIO_REG(int_id);
    size_t off = GIC_PRIO_OFF(int_id);
    uint32_t mask = BIT32_MASK(off, GIC_PRIO_BITS);

    spin_lock(&gicd_lock);

    gicd->IPRIORITYR[reg_ind] =
        (gicd->IPRIORITYR[reg_ind] & ~mask) | ((((uint32_t)prio) << off) & mask);

    spin_unlock(&gicd_lock);
}

void gicd_set_pend(irqid_t int_id, bool pend)
{
    size_t reg_ind = GIC_INT_REG(int_id);
    if (pend) {
        gicd->ISPENDR[reg_ind] = GIC_INT_MASK(int_id);
    } else {
        gicd->ICPENDR[reg_ind] = GIC_INT_MASK(int_id);
    }
}

bool gicd_get_pend(irqid_t int_id)
{
    return (gicd->ISPENDR[GIC_INT_REG(int_id)] & GIC_INT_MASK(int_id)) != 0;
}

void gicd_set_act(irqid_t int_id, bool act)
{
    size_t reg_ind = GIC_INT_REG(int_id);

    if (act) {
        gicd->ISACTIVER[reg_ind] = GIC_INT_MASK(int_id);
    } else {
        gicd->ICACTIVER[reg_ind] = GIC_INT_MASK(int_id);
    }
}

bool gicd_get_act(irqid_t int_id)
{
    return (gicd->ISACTIVER[GIC_INT_REG(int_id)] & GIC_INT_MASK(int_id)) != 0;
}

void gicd_set_enable(irqid_t int_id, bool en)
{
    size_t reg_ind = GIC_INT_REG(int_id);
    uint32_t bit = GIC_INT_MASK(int_id);

    if (en) {
        gicd->ISENABLER[reg_ind] = bit;
    } else {
        gicd->ICENABLER[reg_ind] = bit;
    }
}
