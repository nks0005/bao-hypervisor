/**
 * Minimal guest for bao on qemu-aarch64-virt.
 * Prints one line to PL011 (UART0 @ 0x9000000) then parks in wfe.
 * Linked at its bao VM base address (see Makefile BASE).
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

msg: .asciz "guest: hello from bao vm\n"
