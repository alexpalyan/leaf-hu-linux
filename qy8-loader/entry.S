/* SPDX-License-Identifier: GPL-2.0-only */
.syntax unified
.arch armv7-a
.arm

.section .text.startup, "ax"
.global _start
.type _start, %function

_start:
    /* Preserve processor and peripheral state BEFORE any changes */
    mrs r0, cpsr
    mrc p15, 0, r1, c1, c0, 0
    ldr r2, =0xFFCC0004
    ldr r2, [r2]
    ldr r3, =0xFFCC0000
    ldr r3, [r3]

    /* Disable interrupts (IRQ and FIQ) for safe bare-metal execution */
    cpsid if

    /* Enable access to CP10/CP11 (VFP/NEON) in CPACR */
    mrc p15, 0, ip, c1, c0, 2
    orr ip, ip, #(0xf << 20)
    mcr p15, 0, ip, c1, c0, 2

    /* Setup aligned stack in RAM */
    ldr sp, =0x08080000
    bic sp, sp, #7

    /* Jump to main(cpsr, sctlr, wtcsr, wtcnt) */
    bl main

.hang:
    b .hang

.size _start, . - _start

.section .note.GNU-stack,"",%progbits
