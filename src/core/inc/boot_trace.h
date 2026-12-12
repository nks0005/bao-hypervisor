/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#ifndef __BOOT_TRACE_H__
#define __BOOT_TRACE_H__

/**
 * Study-only UART traces (BOOT_TRACE=y / run.sh default).
 * PL011 @ BOOT_TRACE_UART — see configs/qemu-test/document/qemu-print.md
 */

#include <types.h>

#if defined(BOOT_TRACE)

void boot_trace_puts(const char* s);
/** All CPUs: "[sync] cpuN <point> <phase>\r\n" (UART spinlock). */
void boot_trace_sync(const char* point, const char* phase);
/** All CPUs: "[vmm] cpuN <msg>\r\n" */
void boot_trace_cpu(const char* msg);
/** Master: PSCI CPU_ON target / entry PC / result */
void boot_trace_psci_on(cpuid_t target_id, unsigned long mpidr, unsigned long entry,
    int32_t result);
/** Secondary: arrived at C after PSCI wake */
void boot_trace_secondary_up(cpuid_t id, unsigned long entry);

#else

static inline void boot_trace_puts(const char* s)
{
    (void)s;
}
static inline void boot_trace_sync(const char* point, const char* phase)
{
    (void)point;
    (void)phase;
}
static inline void boot_trace_cpu(const char* msg)
{
    (void)msg;
}
static inline void boot_trace_psci_on(cpuid_t target_id, unsigned long mpidr, unsigned long entry,
    int32_t result)
{
    (void)target_id;
    (void)mpidr;
    (void)entry;
    (void)result;
}
static inline void boot_trace_secondary_up(cpuid_t id, unsigned long entry)
{
    (void)id;
    (void)entry;
}

#endif

#endif /* __BOOT_TRACE_H__ */
