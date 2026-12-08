/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <arch/bao.h>
#include <arch/sysregs.h>
#include <asm_defs.h>

#define ENTRY_SIZE   (0x80)

.text 

.macro SAVE_HYP_GPRS

    sub sp, sp, 32*8

    stp x0, x1,   [sp, #(8*0)]
    stp x2, x3,   [sp, #(8*2)]
    stp x4, x5,   [sp, #(8*4)]
    stp x6, x7,   [sp, #(8*6)]
    stp x8, x9,   [sp, #(8*8)]
    stp x10, x11, [sp, #(8*10)]
    stp x12, x13, [sp, #(8*12)]
    stp x14, x15, [sp, #(8*14)]
    stp x16, x17, [sp, #(8*16)]
    stp x18, x19, [sp, #(8*18)]
    stp x20, x21, [sp, #(8*20)]
    stp x22, x23, [sp, #(8*22)]
    stp x24, x25, [sp, #(8*24)]
    stp x26, x27, [sp, #(8*26)]
    stp x28, x29, [sp, #(8*28)]
    mov x29, sp 
    add x29, x29, 32*8
    stp x30, x29, [sp, #(8*30)]

.endm

/*
 * 게스트(EL1) → EL2 trap 진입 프롤로그.
 * vcpu->regs에 GPR + ELR_EL2/SPSR_EL2를 저장하고 hyp 스택으로 전환한다.
 * 이후 C 핸들러(aborts_sync_handler / gic_handle)가 호출된다.
 */
.macro VM_EXIT

    stp x0, x1,   [sp, #(8*0)]
    stp x2, x3,   [sp, #(8*2)]
    stp x4, x5,   [sp, #(8*4)]
    stp x6, x7,   [sp, #(8*6)]
    stp x8, x9,   [sp, #(8*8)]
    stp x10, x11, [sp, #(8*10)]
    stp x12, x13, [sp, #(8*12)]
    stp x14, x15, [sp, #(8*14)]
    stp x16, x17, [sp, #(8*16)]
    stp x18, x19, [sp, #(8*18)]
    stp x20, x21, [sp, #(8*20)]
    stp x22, x23, [sp, #(8*22)]
    stp x24, x25, [sp, #(8*24)]
    stp x26, x27, [sp, #(8*26)]
    stp x28, x29, [sp, #(8*28)]
    str x30,      [sp, #(8*30)]

    /* 게스트 재개 주소/모드 — eret 때 다시 복원 */
    mrs x0, ELR_EL2
    mrs x1, SPSR_EL2
    stp x0, x1,   [sp, #(8*31)]

    /* tpidr_el2 = struct cpu* → hyp 전용 스택으로 SP 교체 */
    mrs x0, tpidr_el2
    ldr x1, =(CPU_STACK_OFF + CPU_STACK_SIZE)
    add x0, x0, x1
    mov sp, x0

    #ifdef MEM_PROT_MPU
    mrs x0, tpidr_el2
    ldr x0, [x0, #CPU_ARCH_PROFILE_MPU_MASK_OFF]
    msr prenr_el2, x0
    #endif /* MEM_PROT_MPU */

.endm

/*
 * EL2 → 게스트 복귀 에필로그. IRQ/sync 처리 후 항상 여기로 온다.
 * 이전: gic_handle 또는 aborts_sync_handler 반환
 * 다음: eret → EL1 게스트 재개
 */
.global vcpu_arch_entry
vcpu_arch_entry:
    mrs x0, tpidr_el2

    #ifdef MEM_PROT_MPU
    ldr x1, [x0, #CPU_VCPU_OFF]
    ldr x1, [x1, #VCPU_ARCH_MASK_OFF]

    mov x2, #CPU_ARCH_PROFILE_MPU_LOCKED_OFF
    add x2, x2, x0
    ldr x2, [x2]

    orr x1, x1, x2
    
    msr prenr_el2, x1
    #endif /* MEM_PROT_MPU */

    /* SP를 vcpu->regs로 두고 저장해 둔 게스트 컨텍스트 복원 */
    ldr x0, [x0, #CPU_VCPU_OFF]
    add x0, x0, #VCPU_REGS_OFF
    mov sp, x0

    ldp x0, x1, [sp, #(8*31)]
    msr ELR_EL2, x0
    msr SPSR_EL2, x1

    ldp x0, x1,   [sp, #(8*0)]
    ldp x2, x3,   [sp, #(8*2)]
    ldp x4, x5,   [sp, #(8*4)]
    ldp x6, x7,   [sp, #(8*6)]
    ldp x8, x9,   [sp, #(8*8)]
    ldp x10, x11, [sp, #(8*10)]
    ldp x12, x13, [sp, #(8*12)]
    ldp x14, x15, [sp, #(8*14)]
    ldp x16, x17, [sp, #(8*16)]
    ldp x18, x19, [sp, #(8*18)]
    ldp x20, x21, [sp, #(8*20)]
    ldp x22, x23, [sp, #(8*22)]
    ldp x24, x25, [sp, #(8*24)]
    ldp x26, x27, [sp, #(8*26)]
    ldp x28, x29, [sp, #(8*28)]
    ldr x30,      [sp, #(8*30)]
    
    eret
    b   .

/*
 * VBAR_EL2가 가리키는 hyp 벡터 테이블.
 * IRQ 학습 경로: lower_el_aarch64_irq / lower_el_aarch64_sync
 */
.balign 0x800
.global _hyp_vector_table	
_hyp_vector_table:

/* 
 * EL2 with SP0
 */  
.balign ENTRY_SIZE
curr_el_sp0_sync:        
    b	.
.balign ENTRY_SIZE
curr_el_sp0_irq:  
    b   .
.balign ENTRY_SIZE
curr_el_sp0_fiq:         
    b	.
.balign ENTRY_SIZE
curr_el_sp0_serror:      
    b	.
          

/* 
 * EL2 with SPx
 */  
.balign ENTRY_SIZE  
curr_el_spx_sync:
    SAVE_HYP_GPRS
    mov x0, sp
    bl	internal_abort_handler        
    b	.
.balign ENTRY_SIZE
curr_el_spx_irq:         
    b	.
.balign ENTRY_SIZE
curr_el_spx_fiq:         
    b	.
.balign ENTRY_SIZE
curr_el_spx_serror:
    SAVE_HYP_GPRS
    mov x0, sp
    bl	internal_abort_handler       
    b	.         

/* 
 * Lower EL using AArch64
 * HCR.IMO 등으로 게스트 IRQ/abort가 여기로 온다.
 */  

/*
 * 게스트 sync trap (GICD MMIO data abort, SMC, sysreg 등).
 * 다음 읽을 심볼: aborts_sync_handler (aborts.c)
 */
.balign ENTRY_SIZE
lower_el_aarch64_sync:
    VM_EXIT
    bl	aborts_sync_handler
    b   vcpu_arch_entry
/*
 * 게스트 IRQ trap (물리 GIC → EL2).
 * 다음 읽을 심볼: gic_handle (gic.c)
 */
.balign ENTRY_SIZE
lower_el_aarch64_irq:    
    VM_EXIT
    bl  gic_handle
    b   vcpu_arch_entry
.balign ENTRY_SIZE
lower_el_aarch64_fiq:    
    b	.
.balign ENTRY_SIZE
lower_el_aarch64_serror: 
    b	.          


/* 
 * Lower EL using AArch32
 */  
.balign ENTRY_SIZE   
lower_el_aarch32_sync:   
    b	.
.balign ENTRY_SIZE
lower_el_aarch32_irq:    
    b	.
.balign ENTRY_SIZE
lower_el_aarch32_fiq:    
    b	.
.balign ENTRY_SIZE
lower_el_aarch32_serror: 
    b	.

.balign ENTRY_SIZE          
