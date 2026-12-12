/**
 * Guest for bao qemu-test (1 VM, 4 vCPUs in config).
 *
 * Only vCPU0 starts PSCI ON and reaches this image immediately.
 * Secondary vCPUs stay in hyp cpu_powerdown until the guest issues PSCI CPU_ON
 * (not implemented here — hyp [sync]/[vmm] logs already show 4-core barriers).
 *
 * Prints one line to PL011 @ 0x9000000 then parks in wfe.
 */

    .section .text
    .globl _start
_start:
    ldr  x0, =0x09000000    /* PL011 UART0 base (qemu virt) */
    adr  x1, msg
1:
    ldrb w2, [x1], #1
    cbz  w2, 2f
    strb w2, [x0]           /* UARTDR */
    b    1b
2:
    wfe
    b    2b

msg: .asciz "guest: hello from bao vm (vCPU0 only; others PSCI OFF)\n"
