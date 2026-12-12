/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>

#if defined(BOOT_TRACE)

#include <boot_trace.h>
#include <cpu.h>
#include <spinlock.h>

#if !defined(BOOT_TRACE_UART)
#error "BOOT_TRACE requires BOOT_TRACE_UART (qemu-aarch64-virt sets it)"
#endif

static spinlock_t boot_trace_lock = SPINLOCK_INITVAL;

static void boot_trace_putc(volatile uint32_t* uart, char c)
{
    while ((uart[0x18 / 4] & (1u << 5)) != 0) {
    }
    *(volatile uint8_t*)uart = (uint8_t)c;
}

void boot_trace_puts(const char* s)
{
    volatile uint32_t* uart = (volatile uint32_t*)(uintptr_t)BOOT_TRACE_UART;

    spin_lock(&boot_trace_lock);
    for (; *s != '\0'; s++) {
        boot_trace_putc(uart, *s);
    }
    spin_unlock(&boot_trace_lock);
}

static void boot_trace_puts_unlocked(volatile uint32_t* uart, const char* s)
{
    for (; *s != '\0'; s++) {
        boot_trace_putc(uart, *s);
    }
}

static void boot_trace_put_u(volatile uint32_t* uart, unsigned long v)
{
    char buf[20];
    size_t i = sizeof(buf);

    buf[--i] = '\0';
    if (v == 0) {
        buf[--i] = '0';
    } else {
        while (v > 0 && i > 0) {
            buf[--i] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    boot_trace_puts_unlocked(uart, &buf[i]);
}

void boot_trace_sync(const char* point, const char* phase)
{
    volatile uint32_t* uart = (volatile uint32_t*)(uintptr_t)BOOT_TRACE_UART;

    spin_lock(&boot_trace_lock);
    boot_trace_puts_unlocked(uart, "[sync] cpu");
    boot_trace_put_u(uart, (unsigned long)cpu()->id);
    boot_trace_puts_unlocked(uart, " ");
    boot_trace_puts_unlocked(uart, point);
    boot_trace_puts_unlocked(uart, " ");
    boot_trace_puts_unlocked(uart, phase);
    boot_trace_puts_unlocked(uart, "\r\n");
    spin_unlock(&boot_trace_lock);
}

void boot_trace_cpu(const char* msg)
{
    volatile uint32_t* uart = (volatile uint32_t*)(uintptr_t)BOOT_TRACE_UART;

    spin_lock(&boot_trace_lock);
    boot_trace_puts_unlocked(uart, "[vmm] cpu");
    boot_trace_put_u(uart, (unsigned long)cpu()->id);
    boot_trace_puts_unlocked(uart, " ");
    boot_trace_puts_unlocked(uart, msg);
    boot_trace_puts_unlocked(uart, "\r\n");
    spin_unlock(&boot_trace_lock);
}

static void boot_trace_put_hex(volatile uint32_t* uart, unsigned long v)
{
    static const char* digits = "0123456789abcdef";
    char buf[2 + sizeof(unsigned long) * 2 + 1];
    size_t i = sizeof(buf);

    buf[--i] = '\0';
    if (v == 0) {
        buf[--i] = '0';
    } else {
        while (v > 0 && i > 0) {
            buf[--i] = digits[v & 0xfu];
            v >>= 4;
        }
    }
    boot_trace_puts_unlocked(uart, "0x");
    boot_trace_puts_unlocked(uart, &buf[i]);
}

void boot_trace_psci_on(cpuid_t target_id, unsigned long mpidr, unsigned long entry,
    int32_t result)
{
    volatile uint32_t* uart = (volatile uint32_t*)(uintptr_t)BOOT_TRACE_UART;

    spin_lock(&boot_trace_lock);
    boot_trace_puts_unlocked(uart, "[psci] CPU_ON cpu");
    boot_trace_put_u(uart, (unsigned long)target_id);
    boot_trace_puts_unlocked(uart, " mpidr=");
    boot_trace_put_hex(uart, mpidr);
    boot_trace_puts_unlocked(uart, " entry=");
    boot_trace_put_hex(uart, entry);
    boot_trace_puts_unlocked(uart, " ctx=0 result=");
    boot_trace_put_u(uart, (unsigned long)(uint32_t)result);
    boot_trace_puts_unlocked(uart, "\r\n");
    spin_unlock(&boot_trace_lock);
}

void boot_trace_secondary_up(cpuid_t id, unsigned long entry)
{
    volatile uint32_t* uart = (volatile uint32_t*)(uintptr_t)BOOT_TRACE_UART;

    spin_lock(&boot_trace_lock);
    boot_trace_puts_unlocked(uart, "[psci] cpu");
    boot_trace_put_u(uart, (unsigned long)id);
    boot_trace_puts_unlocked(uart, " woke -> PC entry=");
    boot_trace_put_hex(uart, entry);
    boot_trace_puts_unlocked(uart, " (same boot.S)\r\n");
    spin_unlock(&boot_trace_lock);
}

#endif /* BOOT_TRACE */
