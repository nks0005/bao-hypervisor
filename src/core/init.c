/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

/**
 * Study (qemu-test load path):
 *   boot.S  →  b init  →  여기.
 * 순서가 곧 의존 순서다. 한 줄씩 따라가며 옆 파일로 들어가면 된다.
 * 체크리스트: configs/qemu-test/document/load.md §2
 *
 * BOOT_TRACE=y (run.sh 기본): 각 [init N] + [sync] 로그가 QEMU 시리얼에 출력.
 */

#include <bao.h>

#include <boot_trace.h>
#include <cpu.h>
#include <mem.h>
#include <interrupts.h>
#include <console.h>
#include <printk.h>
#include <platform.h>
#include <vmm.h>

void init(cpuid_t cpu_id)
{
    /**
     * These initializations must be executed first and in fixed order.
     */

    /* [init 1] cpu_init — per-CPU 구조체, msg 큐, master면 cpu_glb_sync 생성
     *          전원 배리어.  → src/core/cpu.c */
    if (cpu_id == CPU_MASTER) {
        boot_trace_puts("[init] 1 cpu_init\r\n");
    }
    cpu_init(cpu_id);

    /* [init 2] mem_init — mem_prot + (master) root page pool / config_init /
     *          예약 메모리.  → src/core/mem.c */
    if (cpu_is_master()) {
        boot_trace_puts("[init] 2 mem_init\r\n");
    }
    mem_init();

    /* -------------------------------------------------------------- */

    /* [init 3] platform_init — weak hook (qemu virt는 사실상 no-op)
     *          → src/core/platform.c */
    if (cpu_is_master()) {
        boot_trace_puts("[init] 3 platform_init\r\n");
    }
    platform_init();

    /* [init 4] console_init — master가 PL011을 hyp AS에 map+enable
     *          (qemu: platform.console.base = 0x9000000)
     *          → src/core/console.c */
    if (cpu_is_master()) {
        boot_trace_puts("[init] 4 console_init\r\n");
    }
    console_init();

    /* [init 5] master만 배너 — qemu-test에서 관측하는
     *          "Bao Hypervisor ..." 한 줄 */
    if (cpu_is_master()) {
        boot_trace_puts("[init] 5 banner\r\n");
        console_printk("Bao Hypervisor %s (%s - %s)\n\r", BAO_VERSION, __DATE__, __TIME__);
    }

    /* [init 6] interrupts_init — GIC 물리 초기화 + IPI + 배리어
     *          → src/core/interrupts.c → arch gic_* */
    if (cpu_is_master()) {
        boot_trace_puts("[init] 6 interrupts_init\r\n");
    }
    interrupts_init();

    /* [init 7] vmm_init — VM assign/alloc → vm_init → vcpu_run(ERET)
     *          정상 경로에선 돌아오지 않음.
     *          → src/core/vmm.c */
    if (cpu_is_master()) {
        boot_trace_puts("[init] 7 vmm_init -> guest\r\n");
    }
    vmm_init();

    /* [init 8] 여기 도달 = 배정 VM 없는 코어 등이 빠져나온 경우 */
    boot_trace_cpu("init hang (should not reach)");
    while (1) { }
}
