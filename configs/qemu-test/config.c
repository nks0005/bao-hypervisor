/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

/**
 * 1-VM / 4-vCPU config for qemu-aarch64-virt (matches virt_desc cpu_num=4).
 * All pCPUs join cpu_glb_sync barriers, then each runs the guest image.
 * Guest: primary prints hello; secondaries print cpu id then wfe.
 *
 * Addresses: RAM 0x40000000+, UART0 0x9000000 (irq 33),
 * GICv3 0x08000000 / 0x080A0000.
 */

#include <config.h>

VM_IMAGE(vm1, "/home/ubuntu/bao-hypervisor/configs/qemu-test/guest/guest.bin")

struct config config = {

    CONFIG_HEADER

    .vmlist_size = 1,
    .vmlist = (struct vm_config[]) {
        {
            .image = {
                .base_addr = 0x46000000,
                .load_addr = VM_IMAGE_OFFSET(vm1),
                .size = VM_IMAGE_SIZE(vm1),
            },

            .entry = 0x46000000,
            /* bit0..bit3 = pCPU 0..3  →  4 cores, no powerdown at vmm_init */
            .cpu_affinity = 0xF,
            .colors = 0x0F0F0F0F,

            .platform = {

                .cpu_num = 4,

                .region_num = 1,
                .regions = (struct vm_mem_region[]) {
                    {
                        .base = 0x46000000,
                        .size = 0x1000000,
                    },
                },

                .dev_num = 1,
                .devs = (struct vm_dev_region[]) {
                    {
                        /* UART0 */
                        .pa = 0x9000000,
                        .va = 0x9000000,
                        .size = 0x1000,
                        .interrupt_num = 1,
                        .interrupts = (irqid_t[]) {33},
                    },
                },

                .arch = {
                    .gic = {
                        .gicd_addr = 0x08000000,
                        .gicc_addr = 0x08010000,
                        .gicr_addr = 0x080A0000,
                    },
                },
            },
        },
    },
};
