/* Exception-vector proof for the MAXVI C27i (RDA8809 / XCPU).
 *
 * The core follows the MIPS-I exception model: the monitor's own handler
 * ends in `jr k0; rfe`, so a SYSCALL vectors to 0x80000080, not the
 * MIPS32 0x80000180.  We install a 4-instruction trampoline at every
 * candidate vector slot that jumps to the real handler placed in
 * uncached PSRAM (0xa2600000).  Running the handler from KSEG1 avoids
 * stale I-cache lines entirely.
 *
 * Scratch area: 0xa2683010
 *   [0] EPC   [1] Cause   [2] magic   [6] continuation address
 *
 * No flash is touched.
 */

    .set noreorder
    .set noat
    .text

    .globl vec_handler
    .globl vec_handler_end
    .globl vec_trigger
    .globl vec_after
    .globl vec_stub
    .globl vec_stub_end

/* Position-independent handler.
 *
 * IMPORTANT: this core's monitor exec stub keeps live state in k0/k1
 * ($26/$27) -- writing them makes the return to the monitor die.  So the
 * handler uses t0/t1 instead.  vec_trigger() saves/restores those around
 * the trap, so clobbering them here is safe.
 */
vec_handler:
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    mfc0    $9, $14             /* EPC */
    nop                         /* MIPS-I: CP0/load delay */
    sw      $9, 0($8)
    mfc0    $9, $13             /* Cause */
    nop
    sw      $9, 4($8)
    lui     $9, 0xdead
    ori     $9, $9, 0xbeef
    sw      $9, 8($8)           /* magic: handler ran */
    lw      $9, 0x18($8)        /* continuation */
    nop                         /* MIPS-I load delay: must not be jr */
    jr      $9
    .word   0x42000010          /* rfe: restore IE/KU mode before returning */
vec_handler_end:
    nop

/* 4-word trampoline copied to each vector slot.  Jumps to the handler
 * above via t2 (NOT k0):  lui $10,hi ; ori $10,$10,lo ; jr $10 ; nop.
 * The two immediates are patched at run time by vec_setup(). */
vec_stub:
    .word   0x3c0a0000
    .word   0x354a0000
    .word   0x01400008
    .word   0x00000000
vec_stub_end:
    nop

/* --- bring-up probes ------------------------------------------------- */
/* Store magic and return.  Tests hand-written asm + VSCRATCH write only. */
    .globl vh_min
vh_min:
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    lui     $9, 0xdead
    ori     $9, $9, 0xbeef
    sw      $9, 8($8)
    jr      $31
    nop

/* Add a CP0 EPC read (t1, not k1). */
    .globl vh_cp0
vh_cp0:
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    mfc0    $9, $14
    nop
    sw      $9, 0($8)
    lui     $9, 0xdead
    ori     $9, $9, 0xbeef
    sw      $9, 8($8)
    jr      $31
    nop

/* Read Cause only. */
    .globl vh_cause
vh_cause:
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    mfc0    $9, $13
    nop
    sw      $9, 4($8)
    jr      $31
    nop

/* Full handler logic, but using t0/t1 instead of k0/k1. */
    .globl vh_full
vh_full:
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    mfc0    $9, $14
    nop
    sw      $9, 0($8)
    mfc0    $9, $13
    nop
    sw      $9, 4($8)
    lui     $9, 0xdead
    ori     $9, $9, 0xbeef
    sw      $9, 8($8)
    lw      $9, 24($8)
    nop
    jr      $9
    nop

/* Same as vh_full but using k0/k1 ($26/$27), exactly like vec_handler. */
    .globl vh_kreg
vh_kreg:
    lui     $26, 0xa268
    ori     $26, $26, 0x3010
    mfc0    $27, $14
    nop
    sw      $27, 0($26)
    mfc0    $27, $13
    nop
    sw      $27, 4($26)
    lui     $27, 0xdead
    ori     $27, $27, 0xbeef
    sw      $27, 8($26)
    lw      $27, 24($26)
    nop
    jr      $27
    nop

/* Add the indirect jump through VSCRATCH[6]. */
    .globl vh_jump
vh_jump:
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    lui     $9, 0xdead
    ori     $9, $9, 0xbeef
    sw      $9, 8($8)
    lw      $9, 24($8)
    nop
    jr      $9
    nop

/* Probe: clobber k0 and return normally.  Expected to kill the monitor
 * return path if k0/k1 really are live in the exec stub. */
    .globl vh_k0
vh_k0:
    lui     $26, 0x1234
    ori     $26, $26, 0x5678
    jr      $31
    nop

/* Probe: clobber k1 and return normally. */
    .globl vh_k1
vh_k1:
    lui     $27, 0x1234
    ori     $27, $27, 0x5678
    jr      $31
    nop

/* Called from C: takes the trap, handler sends us to vec_after.
 *
 * t0..t3 are saved across the trap because both the vector stub and the
 * handler use them (k0/k1 must not be touched -- see vec_handler). */
vec_trigger:
    addiu   $29, $29, -16
    sw      $8, 0($29)
    sw      $9, 4($29)
    sw      $10, 8($29)
    sw      $11, 12($29)
    syscall
vec_after:
    lw      $8, 0($29)
    lw      $9, 4($29)
    lw      $10, 8($29)
    lw      $11, 12($29)
    addiu   $29, $29, 16
    jr      $31
    nop

/* Continuation for probes that call the handler directly from C (no
 * register save was pushed), so it must not adjust $sp. */
    .globl vec_after_plain
vec_after_plain:
    jr      $31
    nop

/* ====================================================================
 * Real exception entry: full context save, syscall + interrupt dispatch.
 *
 * Installed at the XCPU BEV=0 general vector 0x81c00280 (physical
 * 0x01c00280) after clearing page-spy watch region 6.
 *
 * Register discipline: the ROM IRQ handler at 0x81e00180 uses k0 ($26)
 * as its return-PC register (`jr k0; rfe`) and never saves k0/k1, so the
 * monitor keeps live state in them across an exec.  The trampoline must
 * therefore not clobber k0/k1 before the handler can save them.  It uses
 * $1 (the assembler temp, never allocated by GCC) instead, and the
 * handler saves/restores k0/k1 like any other register.  $1 is the only
 * register that is not restored, and it is never live in compiled code.
 *
 * The frame layout is fixed and mirrored by EXC_R_* in remote.c:
 *   [0]  $1  [1]  $2  [2]  $3  [3]  $4  [4]  $5  [5]  $6  [6]  $7
 *   [7]  $8  [8]  $9  [9]  $10 [10] $11 [11] $12 [12] $13 [13] $14
 *   [14] $15 [15] $16 [16] $17 [17] $18 [18] $19 [19] $20 [20] $21
 *   [21] $22 [22] $23 [23] $24 [24] $25 [25] $28 [26] $30 [27] $31
 *   [28] $26 (k0)  [29] $27 (k1)  [30] return PC  [31] interrupted $sp
 * ==================================================================== */
    .text
    .globl exc_vector
exc_vector:
    lui     $1, %hi(exc_handler)
    addiu   $1, $1, %lo(exc_handler)
    jr      $1
    nop

    .globl exc_handler
    .globl exc_handler_end
exc_handler:
    /* Build the frame just below the interrupted sp.  Nothing but $1 has
     * been clobbered at this point, so k0/k1 are saved intact. */
    addiu   $29, $29, -128
    sw      $1,    0($29)
    sw      $2,    4($29)
    sw      $3,    8($29)
    sw      $4,   12($29)
    sw      $5,   16($29)
    sw      $6,   20($29)
    sw      $7,   24($29)
    sw      $8,   28($29)
    sw      $9,   32($29)
    sw      $10,  36($29)
    sw      $11,  40($29)
    sw      $12,  44($29)
    sw      $13,  48($29)
    sw      $14,  52($29)
    sw      $15,  56($29)
    sw      $16,  60($29)
    sw      $17,  64($29)
    sw      $18,  68($29)
    sw      $19,  72($29)
    sw      $20,  76($29)
    sw      $21,  80($29)
    sw      $22,  84($29)
    sw      $23,  88($29)
    sw      $24,  92($29)
    sw      $25,  96($29)
    sw      $28, 100($29)
    sw      $30, 104($29)
    sw      $31, 108($29)
    sw      $26, 112($29)           /* k0: still intact */
    sw      $27, 116($29)           /* k1: still intact */
    addiu   $26, $29, 128
    sw      $26, 124($29)           /* interrupted sp */

    mfc0    $4, $13                 /* a0 = Cause */
    nop
    mfc0    $5, $14                 /* a1 = EPC */
    nop
    sw      $5, 120($29)            /* frame[30] = return PC (default EPC) */

    /* Reset-surviving markers: if the phone resets we can read these back. */
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    lui     $9, 0xe0e0
    ori     $9, $9, 0x0001
    sw      $9, 32($8)              /* VSCRATCH[8]  = handler entered */
    sw      $4, 36($8)              /* VSCRATCH[9]  = Cause */
    sw      $5, 40($8)              /* VSCRATCH[10] = EPC */

    /* exc_mode == 0: inline syscall completion, no C call at all.  This is
     * the bisection variant: it isolates the C dispatcher from the
     * save/restore machinery. */
    lui     $8, %hi(exc_mode)
    addiu   $8, $8, %lo(exc_mode)
    lw      $9, 0($8)
    nop
    bnez    $9, 1f
    nop
    li      $9, 0x68ac
    sw      $9, 4($29)              /* frame[1] = v0 */
    addiu   $9, $5, 4
    sw      $9, 120($29)            /* return PC = EPC + 4 */
    b       2f
    nop
1:
    move    $6, $29                 /* a2 = saved frame */
    jal     exc_dispatch
    nop

    /* marker: dispatcher returned */
    lui     $8, 0xa268
    ori     $8, $8, 0x3010
    lui     $9, 0xd0d0
    ori     $9, $9, 0x0002
    sw      $9, 52($8)              /* VSCRATCH[13] = dispatcher returned */
2:
    /* Restore everything.  $1 ends up holding the return PC, which is
     * safe because compiled code never keeps a live value in $1. */
    lw      $26, 112($29)           /* k0 */
    lw      $27, 116($29)           /* k1 */
    lw      $1,  120($29)           /* $1 = return PC */
    lw      $2,    4($29)
    lw      $3,    8($29)
    lw      $4,   12($29)
    lw      $5,   16($29)
    lw      $6,   20($29)
    lw      $7,   24($29)
    lw      $8,   28($29)
    lw      $9,   32($29)
    lw      $10,  36($29)
    lw      $11,  40($29)
    lw      $12,  44($29)
    lw      $13,  48($29)
    lw      $14,  52($29)
    lw      $15,  56($29)
    lw      $16,  60($29)
    lw      $17,  64($29)
    lw      $18,  68($29)
    lw      $19,  72($29)
    lw      $20,  76($29)
    lw      $21,  80($29)
    lw      $22,  84($29)
    lw      $23,  88($29)
    lw      $24,  92($29)
    lw      $25,  96($29)
    lw      $28, 100($29)
    lw      $30, 104($29)
    lw      $31, 108($29)
    lw      $29, 124($29)           /* restore interrupted sp (last) */
    jr      $1
    rfe
exc_handler_end:
    nop

    .bss
    .align 4
    .globl exc_stack
exc_stack:
    .space 8192
    .globl exc_stack_end
exc_stack_end:

    .data
    .align 2
    .globl exc_mode
exc_mode:
    .word   1
