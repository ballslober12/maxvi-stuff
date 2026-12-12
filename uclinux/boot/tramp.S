/* I-cache invalidating trampoline for the RDA8809.
 *
 * The ROM exec path only invalidates the D-cache (`0xbc000002`) before
 * jumping to the payload, so a payload loaded over a previously executed
 * address can run stale I-cache lines.  This trampoline lives at its own
 * stable address (0x02580000) and never changes, so even if its own lines are
 * cached the instructions are identical.  It invalidates the whole I-cache
 * (`0xbc000001`, `boot_InvalidICache` in the ROM) and then jumps to the real
 * payload at 0x02500000 with a cold I-cache.
 *
 * $ra is left untouched, so the payload still returns to the monitor.
 */
    .set noreorder
    .section .text.start, "ax", @progbits
    .globl _start
    .ent _start
_start:
    .word   0xbc000001          /* boot_InvalidICache: invalidate I-cache */
    nop
    nop
    nop
    nop
    lui     $25, 0x0250
    ori     $25, $25, 0x0000    /* 0x02500000 */
    jr      $25
    nop
    .end _start
