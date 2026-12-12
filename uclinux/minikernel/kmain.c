/* Stage-0 "kernel" for the MAXVI C27i (RDA8809).
 *
 * Bare-metal bring-up image, NOT Linux.
 *
 * While bringing the console up, `arg` selects how far to go and the return
 * value (left in $v0 by the ABI, recorded by the monitor at 0x01c000b0) is a
 * marker 0x5a0000NN.  That lets one loaded image bisect a fault without a
 * rebuild:
 *
 *   arg 0 : startup only            -> 0x5a000000
 *   arg 1 : + set colours           -> 0x5a000001
 *   arg 2 : + clear framebuffer     -> 0x5a000002
 *   arg 3 : + one text line         -> 0x5a000003
 *   arg 4 : + full boot log         -> 0x5a000004
 *   arg >=16 : full log + keypad polling for `arg` rounds
 */

#include "platform.h"

typedef unsigned int   u32;

#define KPD0      (*(volatile u32 *)0xa1a05000u)
#define KPD1      (*(volatile u32 *)0xa1a05004u)
#define KPD_IRQ   (*(volatile u32 *)0xa1a05014u)

void fbcon_clear(void);
void fbcon_puts(const char *s);
void fbcon_putc(char c);
void fbcon_set_colors(unsigned short fg, unsigned short bg);
void fbcon_set_pos(int col, int row);
void fbcon_puts_at(int col, int row, const char *s, int width);
void fbcon_hex8(unsigned int v);
void fbcon_dec(unsigned int v);
u32 shell_run(void);
u32 remote_run(void);

static void log_line(const char *s)
{
    wdt_kick();
    fbcon_puts(s);
    fbcon_putc('\n');
}

static void spin(unsigned int n)
{
    volatile unsigned int i;
    for (i = 0; i < n; i++) {
        if ((i & 0x1ffu) == 0)
            wdt_kick();
    }
}

static void boot_log(void)
{
    log_line("MAXVI C27i");
    log_line("RDA8809 stage0");
    log_line("----------------");
    log_line("RAM only no flash");
    log_line("MIPS32 LE no MMU");
    log_line("PSRAM 8 MiB");
    log_line("FB 128x160");
    log_line("LCD CONSOLE OK");
    log_line("----------------");
    log_line("NOT Linux no MMU");
    log_line("custom bare metal");
    log_line("----------------");
    log_line("timer irq keypad");
    log_line("stage0 alive");
}

/* Keypad capture: record every distinct (K0,K1) pair into PSRAM so the host
 * can read the sequence back after the payload returns.
 *
 *   buffer at 0xa2700000 (KSEG1), read back at physical 0x02700000
 *   [0] magic 0x4b455943 ("KEYC")
 *   [1] number of captured pairs
 *   [2] idle K0 when capture started
 *   [3] idle K1 when capture started
 *   [4..] pairs of K0,K1
 */
#define CAP ((volatile u32 *)0xa2700000u)
#define CAP_MAGIC 0x4b455943u
#define CAP_MAX   120u

/* Wait until (KPD0,KPD1) has held a new value for a few samples.  Returns
 * the settled state, which may be idle (0,0). */
static void key_wait_stable(u32 *out0, u32 *out1)
{
    u32 last0 = KPD0, last1 = KPD1, s0, s1;
    int stable = 0;

    for (;;) {
        wdt_kick();
        s0 = KPD0;
        s1 = KPD1;
        if (s0 == last0 && s1 == last1) {
            if (stable < 4)
                stable++;
        } else {
            last0 = s0;
            last1 = s1;
            stable = 0;
        }
        if (stable == 3) {
            *out0 = s0;
            *out1 = s1;
            return;
        }
        spin(2000);
    }
}

/* Guided capture: the phone prompts for 0,1,...,9,*,#,OK in turn and records
 * the bitmap of each press.  The host then maps them unambiguously. */
static u32 keypad_capture(void)
{
    u32 cnt = 0, k0, k1, i;

    CAP[0] = CAP_MAGIC;
    CAP[1] = 0;
    CAP[2] = 0;
    CAP[3] = 0;

    fbcon_clear();
    fbcon_set_pos(0, 0);
    fbcon_puts("GUIDED KEY MAP\n");
    fbcon_puts("press the key\n");
    fbcon_puts("shown, then\n");
    fbcon_puts("let it go\n");
    fbcon_puts_at(0, 8, "press:", 6);
    fbcon_puts_at(0, 12, "K0=", 3);
    fbcon_puts_at(0, 13, "N=", 2);

    for (i = 0; i < 13; i++) {
        fbcon_set_pos(7, 8);
        fbcon_puts("          ");
        fbcon_set_pos(7, 8);
        if (i < 12) {
            static const char seq[] = "0123456789*#";
            fbcon_putc(seq[i]);
        } else {
            fbcon_puts("OK");
        }

        /* Wait for a fresh press. */
        do {
            key_wait_stable(&k0, &k1);
        } while (k0 == 0 && k1 == 0);

        if (cnt < CAP_MAX) {
            CAP[4 + cnt * 2] = k0;
            CAP[5 + cnt * 2] = k1;
            cnt++;
            CAP[1] = cnt;
        }
        fbcon_set_pos(3, 12);
        fbcon_puts("        ");
        fbcon_set_pos(3, 12);
        fbcon_hex8(k0);
        fbcon_set_pos(2, 13);
        fbcon_puts("  ");
        fbcon_set_pos(2, 13);
        fbcon_dec(cnt);

        /* Wait for release before prompting the next key. */
        do {
            key_wait_stable(&k0, &k1);
        } while (k0 != 0 || k1 != 0);
    }

    fbcon_set_pos(0, 15);
    fbcon_puts("done\n");
    wdt_kick();
    return 0x5a000d00u | (cnt & 0xffu);
}

u32 kmain(u32 arg)
{
    u32 k0, k1, last0 = 0xffffffffu, last1 = 0xffffffffu;
    u32 irq, stage = arg & 0xffu;
    unsigned int i, n;

    wdt_kick();

    /* Echo mode: return the exec argument verbatim.  The monitor's mailbox
     * writes are occasionally lost, so this lets the host prove exactly which
     * argument the ROM stub read (marker == arg). */
    if (arg & 0x80000000u)
        return arg;

    /* PC-controlled remote command: read CMD from PSRAM, run, return output.
     * Must come before the boot-log stages so a command run is quick and does
     * not repaint the whole screen. */
    if (arg & 0x8000u)
        return remote_run();

    if (stage == 0)
        return 0x5a000000u;

    fbcon_set_colors(0xffff, 0x0000);
    if (stage == 1)
        return 0x5a000001u;

    fbcon_clear();
    if (stage == 2)
        return 0x5a000002u;

    fbcon_puts("TEST\n");
    if (stage == 3)
        return 0x5a000003u;

    fbcon_clear();
    boot_log();

    /* keypad capture mode: boot log, then record key bitmaps and return */
    if (arg & 0x2000u)
        return keypad_capture();

    /* interactive shell (bare-metal, RAM only) */
    if (arg & 0x4000u)
        return shell_run();

    if (stage == 4)
        return 0x5a000004u;

    /* full log + keypad readout */
    {
        /* volatile keeps the clamp from becoming a MOVZ (not implemented) */
        volatile u32 nv = arg;
        if (nv > 200000u)
            nv = 200000u;
        n = nv;
    }

    fbcon_puts_at(0, 15, "keypad test", 16);
    fbcon_puts_at(0, 16, "K0=--------", 16);
    fbcon_puts_at(0, 17, "K1=--------", 16);
    fbcon_puts_at(0, 18, "IR=--------", 16);
    fbcon_puts_at(0, 19, "press keys", 16);

    for (i = 0; i < n; i++) {
        wdt_kick();
        k0 = KPD0;
        k1 = KPD1;
        irq = KPD_IRQ;
        if (k0 != last0 || k1 != last1) {
            last0 = k0;
            last1 = k1;

            fbcon_set_pos(0, 16);
            fbcon_puts("K0=");
            fbcon_hex8(k0);
            fbcon_set_pos(0, 17);
            fbcon_puts("K1=");
            fbcon_hex8(k1);
            fbcon_set_pos(0, 18);
            fbcon_puts("IR=");
            fbcon_hex8(irq);
            fbcon_putc(' ');
        }
        spin(4000);
    }

    fbcon_set_pos(0, 19);
    fbcon_puts("ret ");
    fbcon_dec(n);
    wdt_kick();
    return 0x5a000005u;
}
