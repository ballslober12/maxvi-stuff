OUTPUT_ARCH(mips)
ENTRY(_start)

SECTIONS
{
    /* Run from the KSEG1 uncached alias of free PSRAM.
     *
     * 0x02000000..0x024fffff holds live monitor/SDK data, and 0x02500000
     * upward is free (0x33 fill in the live dump).
     *
     * KSEG0 data accesses to PSRAM (0x025xxxxx) reset this core, even though
     * instruction fetch and monitor-issued accesses from the same address
     * work.  KSEG1 (0xa2500000) is uncached and verified safe, and it also
     * removes stale I-cache behaviour entirely.  The ROM monitor can only
     * write to physical 0x02500000, so that is where the image is loaded;
     * the KSEG1 alias is the same memory, so a jump to 0xa2500000 runs it.
     */
    . = 0xa2500000;

    .text : {
        *(.text.start)
        *(.text*)
    }

    .rodata : { *(.rodata*) }

    .data : { *(.data*) }

    __bss_start = .;
    .bss : {
        *(.bss*)
        *(COMMON)
    }
    __bss_end = .;
}
