## SPDX-License-Identifier: Apache-2.0
## Copyright (c) Bao Project and Contributors. All rights reserved.

# Architecture definition
ARCH:=armv8
# CPU definition
CPU:=cortex-a53

GIC_VERSION:=GICV3

drivers = pl011_uart

platform_description:=virt_desc.c

platform-cppflags =
platform-cflags = -mtune=$(CPU)
platform-asflags =
platform-ldflags =

# PL011 UART0 base on qemu virt — used by boot.S / boot_trace.c BOOT_TRACE markers
ifeq ($(BOOT_TRACE),y)
platform-cppflags += -DBOOT_TRACE_UART=0x09000000
endif
