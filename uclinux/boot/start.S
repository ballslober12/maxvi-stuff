/* Stage-0 entry point for the MAXVI C27i (RDA8809).
 *
 * The monitor jumps here with `jalr`, so $ra is the return address into the
 * ROM exec stub.  This stub kicks the watchdog, optionally installs a stack,
 * clears BSS, calls kmain(), and returns to the monitor.
 *
 * Register discipline: the ROM exec stub keeps the monitor's stack pointer in
 * $s0 across our call, so $s0 must never be touched.  We also touch no other
 * callee-saved register, and we keep no state in memory: only $t0..$t2, $v0,
 * $a0 and (when asked) $sp are modified.  That keeps the stub's return path
 * intact even if the payload faults.
 *
 * Bisect controls in a0 (all optional; 0 = normal boot):
 *   0x0100  early return, marker 0x5a000000 | (a0 & 0xf00), no kmain
 *   0x0200  skip watchdog programming
 *   0x0400  skip BSS clear
 *   0x1000  install the PSRAM stack (default: keep the monitor's stack)
 */
    .set noreorder
    .set noat

    .section .text.start, "ax", @progbits
    .globl _start
    .ent _start
_start:
    /* --- preserve the monitor's k0/k1 ----------------------------------
     * The ROM exec stub keeps live state in $26/$27 across our call.  The
     * exception handler uses k0 as scratch, so stash the originals in
     * .data (not .bss, which is cleared below) and put them back just
     * before returning to the stub. */
    lui     $8, %hi(saved_k0)
    addiu   $8, $8, %lo(saved_k0)
    sw      $26, 0($8)
    sw      $27, 4($8)

    /* --- watchdog (skippable) ------------------------------------------ */
    andi    $10, $4, 0x0200
    bnez    $10, 1f
    nop
    lui     $8, 0xa1a0
    ori     $8, $8, 0x2000          /* 0xa1a02000 WDT base */
    lui     $9, 0x00ff
    ori     $9, $9, 0xfffe
    sw      $9, 0x0c($8)            /* maximum period */
    li      $9, 1
    sw      $9, 0x08($8)            /* start */
    li      $9, 0x00010000
    sw      $9, 0x08($8)            /* kick */
1:

    /* --- optional private stack ---------------------------------------- */
    andi    $10, $4, 0x1000
    beqz    $10, 2f
    nop
    lui     $29, 0xa260
    ori     $29, $29, 0x0000        /* sp = 0xa2600000 */
2:

    /* --- .bss clear (skippable) ---------------------------------------- */
    andi    $10, $4, 0x0400
    bnez    $10, 4f
    nop
    lui     $8, %hi(__bss_start)
    addiu   $8, $8, %lo(__bss_start)
    lui     $9, %hi(__bss_end)
    addiu   $9, $9, %lo(__bss_end)
3:
    beq     $8, $9, 4f
    nop
    sw      $0, 0($8)
    b       3b
    addiu   $8, $8, 4
4:

    /* --- early-return bisect -------------------------------------------- */
    andi    $10, $4, 0x0100
    bnez    $10, 6f
    nop

    /* --- call kmain -----------------------------------------------------
     * jalr overwrites $ra, so preserve the exec stub's return address on the
     * stack.  kmain preserves $sp, and the stub restores $sp itself anyway.
     */
    addiu   $29, $29, -8
    sw      $31, 4($29)
    lui     $9, %hi(kmain)
    ori     $9, $9, %lo(kmain)
    jalr    $9
    nop
    lw      $31, 4($29)
    addiu   $29, $29, 8
    b       7f
    nop
6:
    andi    $2, $4, 0x0f00
    lui     $8, 0x5a00
    or      $2, $2, $8              /* marker 0x5a000x00 */
7:

    /* restore the monitor's k0/k1 before returning to the exec stub */
    lui     $8, %hi(saved_k0)
    addiu   $8, $8, %lo(saved_k0)
    lw      $26, 0($8)
    lw      $27, 4($8)

    /* feed once more, then return to the exec stub */
    lui     $8, 0xa1a0
    ori     $8, $8, 0x2000
    li      $9, 0x00010000
    sw      $9, 0x08($8)
    jr      $31
    nop
    .end _start

    .data
    .align 4
saved_k0:
    .word   0
saved_k1:
    .word   0
