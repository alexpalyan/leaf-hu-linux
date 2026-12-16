/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * entry.S: Initial entry point for qy7-loader on Renesas SH-4A (Clarion QY7)
 * Loaded at address 0x88000000 (P1 cached memory).
 * BOOTENHN loader jumps to 0x88000004.
 */

    .section .trampoline, "ax"
    .align 2
    .global _trampoline_start
_trampoline_start:
    nop
    nop
    /* 0x88000004: BOOTENHN entry point (r4 = 0x88000004, jmp @r4) */
    mov.l   .Ltarget_start, r0
    nop
    jmp     @r0
    nop

    .align 2
.Ltarget_start:
    .long   _start

    .section .text, "ax"
    .align 2
    .global _start
_start:
    /* Preserve entry registers in .noinit, outside the .bss clear range. */
    mov.l   .Lsaved_regs_addr, r1
    mov.l   r0, @(0, r1)
    /* Save R1..R14 (offset 0..56) */
    mov.l   r2, @(8, r1)
    mov.l   r3, @(12, r1)
    mov.l   r4, @(16, r1)
    mov.l   r5, @(20, r1)
    mov.l   r6, @(24, r1)
    mov.l   r7, @(28, r1)
    mov.l   r8, @(32, r1)
    mov.l   r9, @(36, r1)
    mov.l   r10, @(40, r1)
    mov.l   r11, @(44, r1)
    mov.l   r12, @(48, r1)
    mov.l   r13, @(52, r1)
    mov.l   r14, @(56, r1)

    /* Move to second half of structure (add #60, r1) */
    add     #60, r1
    mov.l   r15, @(0, r1)   /* SP */

    /* System registers */
    stc     sr, r0
    mov.l   r0, @(4, r1)
    sts     pr, r0
    mov.l   r0, @(8, r1)
    stc     vbr, r0
    mov.l   r0, @(12, r1)
    stc     gbr, r0
    mov.l   r0, @(16, r1)
    sts     mach, r0
    mov.l   r0, @(20, r1)
    sts     macl, r0
    mov.l   r0, @(24, r1)

    /* 2. Setup our own stack */
    mov.l   .Lstack_top, r15

    /* 3. Clear .bss section */
    mov.l   .Lbss_start, r2
    mov.l   .Lbss_end, r3
    mov     #0, r0
.Lclear_bss:
    cmp/hs  r3, r2
    bt      .Lcall_main
    mov.l   r0, @r2
    add     #4, r2
    bra     .Lclear_bss
    nop

.Lcall_main:
    /* 4. Call C entry point c_main() */
    mov.l   .Lc_main, r0
    jsr     @r0
    nop

    /* 5. Halt processor if main returns */
.Lhang:
    sleep
    bra     .Lhang
    nop

    .align 2
.Lsaved_regs_addr:
    .long   saved_regs
.Lstack_top:
    .long   0x8800FF00
.Lbss_start:
    .long   __bss_start
.Lbss_end:
    .long   __bss_end
.Lc_main:
    .long   c_main
