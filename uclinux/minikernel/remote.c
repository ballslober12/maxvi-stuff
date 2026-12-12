/* Remote command runner for the MAXVI C27i.
 *
 * The ROM monitor is single-threaded: while a payload runs it does not service
 * USB, so a payload cannot stream keystrokes.  Instead the host writes one
 * command into PSRAM, launches this payload, and reads the output back after it
 * returns.  That gives a real PC-side shell with the phone doing the work.
 *
 * Shared buffers (physical addresses; payload uses KSEG1):
 *   0x02680000  command string, NUL terminated (512 bytes)
 *   0x02681000  output string, NUL terminated (8192 bytes)
 *   0x02683000  state: [0] magic, [1] LCD row, [2] sequence, [3] status
 *
 * Nothing here writes flash.
 */

#include "platform.h"

typedef unsigned int u32;

#define KPD0 (*(volatile u32 *)0xa1a05000u)
#define KPD1 (*(volatile u32 *)0xa1a05004u)

#define CMD   ((volatile char *)0xa2680000u)
#define OUT   ((volatile char *)0xa2681000u)
#define STATE ((volatile u32 *)0xa2683000u)

#define OUT_SIZE  8192u
#define LCD_MAX   512u
#define LCD_MAGIC 0x52454d54u   /* "REMT" */

void fbcon_clear(void);
void fbcon_puts(const char *s);
void fbcon_putc(char c);
void fbcon_set_colors(unsigned short fg, unsigned short bg);
void fbcon_set_pos(int col, int row);
int  fbcon_row(void);

static u32 opos;

static void out_ch(char c)
{
    if (opos < OUT_SIZE - 1) {
        OUT[opos] = c;
        opos++;
    }
}

static void out_str(const char *s)
{
    while (*s)
        out_ch(*s++);
}

static void out_dec(u32 v)
{
    char b[12];
    int i = 0;
    if (v == 0u) {
        out_ch('0');
        return;
    }
    while (v && i < (int)sizeof(b)) {
        b[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (i--)
        out_ch(b[i]);
}

static void out_hex(u32 v)
{
    int i;
    out_str("0x");
    for (i = 28; i >= 0; i -= 4) {
        u32 d = (v >> i) & 0xfu;
        if (d < 10u)
            out_ch((char)('0' + d));
        else
            out_ch((char)('a' + d - 10u));
    }
}

static int tok_is(const char *s, u32 n, const char *lit)
{
    u32 i;
    for (i = 0; i < n; i++) {
        if (lit[i] == 0 || s[i] != lit[i])
            return 0;
    }
    return lit[n] == 0;
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

static u32 parse_hex(const char **pp)
{
    const char *p = skip_ws(*pp);
    u32 v = 0;

    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
        p += 2;
    for (;;) {
        char c = *p;
        u32 d;
        if (c >= '0' && c <= '9')
            d = (u32)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (u32)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = (u32)(c - 'A' + 10);
        else
            break;
        v = (v << 4) | d;
        p++;
    }
    *pp = p;
    return v;
}

static u32 parse_dec(const char **pp)
{
    const char *p = skip_ws(*pp);
    u32 v = 0;

    while (*p >= '0' && *p <= '9') {
        v = v * 10u + (u32)(*p - '0');
        p++;
    }
    *pp = p;
    return v;
}

/* Convert a low physical address to its KSEG1 alias. */
static u32 kseg1(u32 a)
{
    if (a < 0x80000000u)
        return a | 0xa0000000u;
    return a;
}

/* Read one CP0 register by number.  Used to probe for a TLB.  Only the
 * registers listed here are touched; an unimplemented CP0 register can raise
 * a reserved-instruction exception, so call this one register per run. */
static u32 cp0_read(u32 n)
{
    u32 v = 0xffffffffu;
    switch (n) {
    case 0:  __asm__ __volatile__("mfc0 %0,$0\n\tnop"  : "=r"(v)); break;
    case 1:  __asm__ __volatile__("mfc0 %0,$1\n\tnop"  : "=r"(v)); break;
    case 2:  __asm__ __volatile__("mfc0 %0,$2\n\tnop"  : "=r"(v)); break;
    case 3:  __asm__ __volatile__("mfc0 %0,$3\n\tnop"  : "=r"(v)); break;
    case 4:  __asm__ __volatile__("mfc0 %0,$4\n\tnop"  : "=r"(v)); break;
    case 5:  __asm__ __volatile__("mfc0 %0,$5\n\tnop"  : "=r"(v)); break;
    case 6:  __asm__ __volatile__("mfc0 %0,$6\n\tnop"  : "=r"(v)); break;
    case 8:  __asm__ __volatile__("mfc0 %0,$8\n\tnop"  : "=r"(v)); break;
    case 10: __asm__ __volatile__("mfc0 %0,$10\n\tnop" : "=r"(v)); break;
    case 12: __asm__ __volatile__("mfc0 %0,$12\n\tnop" : "=r"(v)); break;
    case 13: __asm__ __volatile__("mfc0 %0,$13\n\tnop" : "=r"(v)); break;
    case 14: __asm__ __volatile__("mfc0 %0,$14\n\tnop" : "=r"(v)); break;
    case 15: __asm__ __volatile__("mfc0 %0,$15\n\tnop" : "=r"(v)); break;
    case 16: __asm__ __volatile__("mfc0 %0,$16\n\tnop" : "=r"(v)); break;
    default: break;
    }
    return v;
}

/* Write one CP0 register.  Same one-register-per-run rule as cp0_read. */
static void cp0_write(u32 n, u32 v)
{
    switch (n) {
    case 12: __asm__ __volatile__("mtc0 %0,$12" : : "r"(v)); break;
    case 13: __asm__ __volatile__("mtc0 %0,$13" : : "r"(v)); break;
    case 14: __asm__ __volatile__("mtc0 %0,$14" : : "r"(v)); break;
    case 15: __asm__ __volatile__("mtc0 %0,$15" : : "r"(v)); break;
    case 16: __asm__ __volatile__("mtc0 %0,$16" : : "r"(v)); break;
    case 0:  __asm__ __volatile__("mtc0 %0,$0"  : : "r"(v)); break;
    case 1:  __asm__ __volatile__("mtc0 %0,$1"  : : "r"(v)); break;
    case 2:  __asm__ __volatile__("mtc0 %0,$2"  : : "r"(v)); break;
    case 3:  __asm__ __volatile__("mtc0 %0,$3"  : : "r"(v)); break;
    case 4:  __asm__ __volatile__("mtc0 %0,$4"  : : "r"(v)); break;
    case 5:  __asm__ __volatile__("mtc0 %0,$5"  : : "r"(v)); break;
    case 6:  __asm__ __volatile__("mtc0 %0,$6"  : : "r"(v)); break;
    default: break;
    }
}

/* MIPS32 select-register access (mfc0/mtc0 with sel).  EBase lives at
 * CP0 $15 sel 1 and decides where exception vectors actually are.
 * Encoded as raw words because the assembler is pinned to MIPS-I. */
static u32 cp0_read_sel(u32 n, u32 sel)
{
    u32 v = 0xffffffffu;
    switch ((n << 3) | (sel & 7u)) {
    case (15u << 3) | 0u: __asm__ __volatile__(".word 0x40027800\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (15u << 3) | 1u: __asm__ __volatile__(".word 0x40027801\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (15u << 3) | 2u: __asm__ __volatile__(".word 0x40027802\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (15u << 3) | 3u: __asm__ __volatile__(".word 0x40027803\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (16u << 3) | 0u: __asm__ __volatile__(".word 0x40028000\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (16u << 3) | 1u: __asm__ __volatile__(".word 0x40028001\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (16u << 3) | 2u: __asm__ __volatile__(".word 0x40028002\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (16u << 3) | 3u: __asm__ __volatile__(".word 0x40028003\n\tmove %0,$2" : "=r"(v) :: "$2"); break;
    case (12u << 3) | 0u: __asm__ __volatile__("mfc0 %0,$12" : "=r"(v)); break;
    default: break;
    }
    return v;
}

static void cp0_write_sel(u32 n, u32 sel, u32 v)
{
    switch ((n << 3) | (sel & 7u)) {
    case (15u << 3) | 0u: __asm__ __volatile__("move $2,%0\n\t.word 0x40827800" :: "r"(v) : "$2"); break;
    case (15u << 3) | 1u: __asm__ __volatile__("move $2,%0\n\t.word 0x40827801" :: "r"(v) : "$2"); break;
    case (15u << 3) | 2u: __asm__ __volatile__("move $2,%0\n\t.word 0x40827802" :: "r"(v) : "$2"); break;
    case (15u << 3) | 3u: __asm__ __volatile__("move $2,%0\n\t.word 0x40827803" :: "r"(v) : "$2"); break;
    case (16u << 3) | 1u: __asm__ __volatile__("move $2,%0\n\t.word 0x40828001" :: "r"(v) : "$2"); break;
    default: break;
    }
}

static u32 cp0_prid(void)
{
    u32 v;
    __asm__ __volatile__("mfc0 %0,$15" : "=r"(v));
    return v;
}

static u32 cp0_config(void)
{
    u32 v;
    __asm__ __volatile__("mfc0 %0,$16" : "=r"(v));
    return v;
}

static u32 cp0_status(void)
{
    u32 v;
    /* MIPS-I: mfc0 result is not visible to the next instruction, so the
     * nop must sit inside the asm block, before any consumer. */
    __asm__ __volatile__("mfc0 %0,$12\n\tnop" : "=r"(v));
    return v;
}

extern const u32 vec_handler[];
extern const u32 vec_handler_end[];
extern const u32 vec_stub[];
extern const u32 vec_stub_end[];
extern void vec_trigger(void);
extern char vec_after[];
extern char vec_after_plain[];
extern void vh_min(void);
extern void vh_cp0(void);
extern void vh_jump(void);
extern void vh_cause(void);
extern void vh_full(void);
extern void vh_kreg(void);
extern void vh_k0(void);
extern void vh_k1(void);

#define VSCRATCH ((volatile u32 *)0xa2683010u)
#define KSCRATCH ((volatile u32 *)0xa0001000u)

#define ST0_ISC 0x00010000u
#define ST0_SWC 0x00200000u

/* Is the cache really isolated by Status.IsC?  Probe with a few byte stores
 * and check that memory underneath was not touched. */
static void cmd_cachetest(void)
{
    u32 flags = cp0_status();
    u32 i;
    volatile unsigned char *p = (volatile unsigned char *)0x80000000u;

    KSCRATCH[0] = 0x11223344u;
    KSCRATCH[1] = 0x55667788u;

    cp0_write(12, (flags | ST0_ISC | ST0_SWC) & ~1u);
    for (i = 0; i < 0x100u; i += 4u)
        p[i] = 0;
    cp0_write(12, flags);

    out_str("before: 0x11223344 0x55667788\n");
    out_str("after:  ");
    out_hex(KSCRATCH[0]);
    out_ch(' ');
    out_hex(KSCRATCH[1]);
    out_ch('\n');
    out_str((KSCRATCH[0] == 0x11223344u && KSCRATCH[1] == 0x55667788u)
                ? "cache isolation works\n"
                : "cache isolation FAILED (memory was zeroed)\n");
}

/* R3000 I-cache invalidate: isolate both caches, then byte-store across one
 * full cache-sized KSEG0 window.  Code running here lives in KSEG1 (uncached)
 * so the isolated I-cache does not affect us. */
static void icache_flush_all(void)
{
    u32 flags = cp0_status();
    u32 i, j;
    volatile unsigned char *p = (volatile unsigned char *)0x80000000u;

    cp0_write(12, (flags | ST0_ISC | ST0_SWC) & ~1u);
    for (i = 0; i < 0x10000u; i += 0x80u) {
        for (j = 0; j < 0x80u; j += 4u)
            p[i + j] = 0;
    }
    cp0_write(12, flags);
}

static void cmd_iflash(void)
{
    icache_flush_all();
    out_str("icache invalidated (R3000 isolate method)\n");
}

/* The XCPU has two undocumented cache-flush opcodes (they are the ones the
 * Ghidra RDA module lists as unknown).  The monitor's own flush routines at
 * 0x33d00 / 0x33d20 consist of exactly these two instructions:
 *
 *     cache 0x0, 0($zero)     -> 0xbc000000
 *     cache 0x0, 2($zero)     -> 0xbc000002
 *
 * The generic MIPS32 Index_Invalidate_I loop is a no-op on this core, which
 * is why stale boot code kept executing from the vector slot. */
static void xcpu_cache_flush(void)
{
    __asm__ __volatile__(".word 0xbc000000" ::: "memory");
    __asm__ __volatile__(".word 0xbc000002" ::: "memory");
}

static void cmd_iflush(void)
{
    xcpu_cache_flush();
    out_str("caches flushed (XCPU magic opcodes)\n");
}

/* The XCPU debug "page spy" at 0xa1a0c000 watches writes to critical
 * regions and raises a fatal exception on any store.  Region 6 covers the
 * exception vector slot 0x81c00280..0x81c00660, so installing a vector
 * resets the phone unless the watch is disarmed first.
 *
 * Register layout (verified on the C27i):
 *   0xa1a0c000  enable bitmap, write-1-to-SET
 *   0xa1a0c008  same bitmap, write-1-to-CLEAR
 *   0xa1a0c010 + n*0x10  descriptor { start | mode<<30, end }
 * Region 6 is bit 6 (0x40).  Clearing it makes 0x81c00280 writable; the
 * change is volatile and is undone by a power cycle. */
static void page_spy_disarm6(void)
{
    *(volatile u32 *)0xa1a0c008u = 0x40u;
}

static void cmd_setebase(void)
{
    u32 before = cp0_read_sel(15, 1);
    out_str("EBase before: ");
    out_hex(before);
    out_ch('\n');
    cp0_write_sel(15, 1, 0x80000000u);
    out_str("EBase after:  ");
    out_hex(cp0_read_sel(15, 1));
    out_ch('\n');
}

/* ====================================================================
 * Real exception dispatch (called from exc_handler in vectors.S).
 *
 * The handler has already saved every GPR into a 128-byte frame and
 * switched to a private stack; frame[] is that save area.  We run with
 * EXL=1, so no nested exceptions can be taken.  Keep this short.
 * ==================================================================== */
extern const u32 exc_vector[];
extern char exc_stack[];
extern char exc_stack_end[];
extern volatile u32 exc_mode;

#define EXC_R_V0   1u
#define EXC_R_A0   3u
#define EXC_R_A1   4u
#define EXC_R_A2   5u
#define EXC_R_RET  30u

volatile u32 exc_count, exc_syscalls, exc_irqs, exc_swirqs, exc_other;
volatile u32 exc_last_cause, exc_last_epc;
volatile u32 tick_count, tick_cause, tick_ip, tick_pend, tick_stat, tick_target;
volatile u32 tick_ts[8];                /* uptime sampled at each tick */
volatile u32 tick_prev_up, tick_min_d, tick_max_d, tick_sum_d;
volatile u32 tick_period;                /* programmed one-shot period */
volatile u32 tick_quiet;                 /* suppress do_tick output (scan) */
volatile u32 tick_snap;                  /* 1 = take REGSNAP pre/post reads.
                                          * Default 0: reading the live timer/
                                          * controller block before arming
                                          * appears to stop the one-shot from
                                          * ever firing (diagnostic only). */
volatile u32 irq_free, it_irqs, it_cause, it_pend, it_up[16];
/* irq_free == 2: sustained clockevent soak, re-armed from inside the ISR. */
volatile u32 soak_n, soak_target, soak_cap, soak_last, soak_min, soak_max;
volatile u32 soak_sum, soak_up0, soak_err, soak_over, soak_cause, soak_ip;
volatile u32 soak_mode, soak_ctl_after;
volatile u32 irq_ic_mode = 2u;           /* 0 all+EOI, 1 timer-bit+EOI, 2 none */
volatile u32 tick_ctrl = 0x61000000u;    /* control-mode bits for +0x00 */
volatile u32 tick_auto;                  /* 1 = test auto-reload (no stop/rearm) */
volatile u32 tick_rearm_isr;             /* 1 = re-arm +0x00 inside the ISR */
/* Interrupt-driven clock service (kernel clockevent). */
volatile u32 clk_running, clk_jiffies, clk_period, clk_up0;
volatile u32 clk_other, clk_other_pend, clk_other_cause;
#define SOAKRES ((volatile u32 *)0xa2683400u)   /* 8 words per mode */
/* Pre/post peripheral snapshot taken by do_tick, so one power cycle tells us
 * the monitor's baseline timer/controller state and exactly what we changed.
 *   [0..9]   TIM +0x00..+0x24 before
 *   [12..23] IC  +0x00..+0x2c before
 *   [24..33] TIM after   [36..47] IC after */
#define REGSNAP ((volatile u32 *)0xa2683500u)

/* Clock-service diagnostics, written from the ISR while it runs.  Unlike
 * VSCRATCH this is updated *during* the run, so it survives a stalled /
 * aborted payload and shows how far the tick got.
 *   [0] jiffies heartbeat   [1] non-timer irqs   [2] pend   [3] cause
 *   [4] up0                 [5] exit reason      [6] last uptime seen
 *   [7] marker 0xc1c00002 */
#define CLKRES     ((volatile u32 *)0xa2683800u)

#define TIM_BASE   ((volatile u32 *)0xa1a02000u)
#define IC_BASE    ((volatile u32 *)0xa1a01000u)
#define TIM_CTL    0u    /* +0x00 control: (period & 0xffffff) | 0x61000000 */
#define TIM_CNT    1u    /* +0x04 down-counter */
#define TIM_UP     5u    /* +0x14 uptime register */
#define TIM_IRQEN  6u    /* +0x18 write 1 = enable IRQ */
#define TIM_IRQDIS 7u    /* +0x1c write 1 = disable IRQ */
#define TIM_IRQCLR 8u    /* +0x20 write status bits to clear */
#define TIM_IRQST  9u    /* +0x24 status */
#define TICK_PERIOD 0x00008000u   /* same value the SDK uses at boot */

void exc_dispatch(u32 cause, u32 epc, u32 *frame)
{
    u32 code = (cause >> 2) & 0x1fu;

    VSCRATCH[11] = 0xd15c0001u;             /* dispatcher entered */
    exc_count++;
    exc_last_cause = cause;
    exc_last_epc = epc;

    if (code == 8u) {                       /* SYSCALL */
        u32 nr = frame[EXC_R_A0];
        exc_syscalls++;
        if (nr == 0u)
            frame[EXC_R_V0] = 0x0000600du;  /* sys_ping */
        else if (nr == 1u)
            frame[EXC_R_V0] = frame[EXC_R_A1] + frame[EXC_R_A2];
        else
            frame[EXC_R_V0] = 0xffffffffu;
        frame[EXC_R_RET] = epc + 4u;        /* resume after syscall */
    } else if (code == 0u) {                /* interrupt */
        u32 ip = (cause >> 8) & 0xffu;
        u32 pend = *IC_BASE;
        u32 tstat = TIM_BASE[TIM_IRQST];
        exc_irqs++;
        tick_cause = cause;
        tick_ip = ip;
        tick_pend = pend;
        tick_stat = tstat;
        VSCRATCH[16] = pend;
        VSCRATCH[17] = tstat;
        VSCRATCH[18] = cause;
        if (ip & 0x01u) {                   /* software interrupt 0 */
            exc_swirqs++;
            cp0_write(13, cp0_read(13) & ~0x100u);
        } else {
            /* Hardware interrupt.  The timer asserts controller pending bit 10
             * (observed pend == 0x400), not bit 2, so clear exactly the bits
             * that are asserted: write them back to +0x0c (write-1-to-clear),
             * which is what hal_IrqDispatch does with -1.  Then EOI. */
            u32 istimer = (pend & 0x400u) != 0u;
            u32 rearm = 0u;

            /* Hard storm cap: if we keep re-entering, quiesce the timer
             * instead of spinning until the watchdog resets the phone. */
            if (irq_free == 2u && exc_irqs > soak_cap) {
                TIM_BASE[TIM_CTL] = 0u;
                TIM_BASE[TIM_IRQDIS] = 1u;
                IC_BASE[9] = 4u;
                soak_err = 2u;
            }

            if (clk_running) {
                if (istimer) {
                    TIM_BASE[TIM_IRQCLR] = 1u;  /* ack */
                    TIM_BASE[TIM_CTL] = 0x61000000u | clk_period; /* re-arm */
                    clk_jiffies++;
                    CLKRES[0] = clk_jiffies;
                } else {
                    /* Non-timer source (USB, etc.).  Record it; the monitor
                     * is suspended while this payload runs, so nothing else
                     * services it. */
                    clk_other++;
                    clk_other_pend = pend;
                    clk_other_cause = cause;
                    CLKRES[1] = clk_other;
                    CLKRES[2] = pend;
                    CLKRES[3] = cause;
                }
            } else if (irq_free == 2u) {
                if (istimer) {
                    u32 up = TIM_BASE[TIM_UP];
                    if (soak_n < soak_target) {
                        if (soak_n == 0u) {
                            soak_up0 = up;
                        } else {
                            u32 d = up - soak_last;
                            if (d < soak_min) soak_min = d;
                            if (d > soak_max) soak_max = d;
                            soak_sum += d;
                        }
                        soak_last = up;
                        soak_n++;
                    } else {
                        soak_over++;
                    }
                    soak_cause = cause;
                    soak_ip = ip;
                    TIM_BASE[TIM_IRQCLR] = 1u;      /* ack source */
                    /* Mode 2/4 stop the one-shot here and restart it after
                     * the controller clear + EOI (mode 2 in the ISR, mode 4
                     * from thread context). */
                    if (soak_mode == 2u || soak_mode == 4u)
                        TIM_BASE[TIM_CTL] = 0u;
                    if (soak_err == 0u && soak_n < soak_target)
                        rearm = 1u;
                    /* Progress in PSRAM survives a later watchdog reset. */
                    VSCRATCH[24] = soak_n;
                    VSCRATCH[25] = up;
                }
            } else if (irq_free) {
                if (istimer) {
                    if (it_irqs < 16u)
                        it_up[it_irqs] = TIM_BASE[TIM_UP];
                    it_irqs++;
                    it_cause = cause;
                    it_pend = pend;
                    TIM_BASE[TIM_IRQCLR] = 1u;
                    TIM_BASE[TIM_CTL] = 0u;
                    VSCRATCH[40] = it_irqs;
                    VSCRATCH[41] = cause;
                    VSCRATCH[42] = TIM_BASE[TIM_UP];
                }
            } else {
                if (istimer) {
                    if (tick_count < tick_target) {
                        u32 up = TIM_BASE[TIM_UP];
                        u32 d;
                        if (tick_count < 8u)
                            tick_ts[tick_count] = up;
                        d = up - tick_prev_up;
                        if (tick_count > 0u) {
                            if (d < tick_min_d) tick_min_d = d;
                            if (d > tick_max_d) tick_max_d = d;
                            tick_sum_d += d;
                        }
                        tick_prev_up = up;
                        tick_count++;
                    }
                    TIM_BASE[TIM_IRQCLR] = 1u;      /* ack timer */
                    if (tick_rearm_isr)
                        TIM_BASE[TIM_CTL] = tick_ctrl | tick_period;
                    else if (!tick_auto)
                        TIM_BASE[TIM_CTL] = 0u;     /* stop one-shot */
                    /* auto-reload mode: leave it running */
                }
            }
            /* Mode 5 test: clear only the timer bit, not every pending source,
             * so a pending USB event in the ROM monitor is not discarded. */
            if (irq_ic_mode == 2u) {
                /* deliberately no controller clear / EOI: does the timer ack
                 * alone deassert the level? */
            } else if (irq_ic_mode == 1u) {
                IC_BASE[3] = 0x400u;
                IC_BASE[5] = 1u;
            } else if (irq_free == 2u && soak_mode == 5u && istimer) {
                IC_BASE[3] = 0x400u;
                IC_BASE[5] = 1u;
            } else {
                IC_BASE[3] = 0xffffffffu;       /* +0x0c clear all (hal_IrqDispatch) */
                IC_BASE[5] = 1u;                /* +0x14 EOI */
            }
            if (irq_free == 2u && istimer) {
                if (rearm) {
                    if (soak_mode == 1u || soak_mode == 5u) {
                        /* Leave the counter running and re-enable the source. */
                        TIM_BASE[TIM_IRQEN] = 1u;
                        IC_BASE[8] = 4u;
                    } else if (soak_mode == 2u) {
                        TIM_BASE[TIM_IRQEN] = 1u;
                        IC_BASE[8] = 4u;
                        TIM_BASE[TIM_CTL] = 0x61000000u | TICK_PERIOD;
                    } else if (soak_mode == 3u) {
                        TIM_BASE[TIM_CTL] = 0x61000000u | TICK_PERIOD;
                    } /* mode 4: thread re-arms */
                    soak_ctl_after = TIM_BASE[TIM_CTL];
                } else {
                    TIM_BASE[TIM_CTL] = 0u;     /* target reached / storm */
                }
            }
        }
        frame[EXC_R_RET] = epc;             /* re-execute interrupted insn */
    } else {                                /* unexpected: skip it */
        exc_other++;
        frame[EXC_R_RET] = epc + 4u;
    }

    VSCRATCH[12] = frame[EXC_R_RET];
}

static u32 exc_saved_vec[4];
static int exc_installed;

static void exc_install(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    u32 i;

    if (!exc_installed)
        for (i = 0; i < 4u; i++)
            exc_saved_vec[i] = v[i];
    page_spy_disarm6();
    for (i = 0; i < 4u; i++)
        v[i] = exc_vector[i];
    xcpu_cache_flush();
    exc_installed = 1;
}

static void exc_uninstall(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    u32 i;

    if (!exc_installed)
        return;
    page_spy_disarm6();
    for (i = 0; i < 4u; i++)
        v[i] = exc_saved_vec[i];
    xcpu_cache_flush();
    exc_installed = 0;
}

static u32 do_syscall(u32 nr, u32 a, u32 b)
{
    register u32 v0 asm("$2");
    __asm__ __volatile__(
        "move $4,%1\n\t"
        "move $5,%2\n\t"
        "move $6,%3\n\t"
        "syscall\n\t"
        "move %0,$2"
        : "=r"(v0)
        : "r"(nr), "r"(a), "r"(b)
        : "$4", "$5", "$6", "memory");
    return v0;
}

/* Safe install/readback test: no exception is taken. */
static void cmd_excvec(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    u32 st = cp0_status();
    u32 i;

    cp0_write(12, st & ~1u);                /* no IRQs while ours is live */
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();

    out_str("vector now:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');
    out_str("exc_vector:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(exc_vector[i]); }
    out_ch('\n');

    exc_uninstall();
    cp0_write(12, st);
    out_str("restored:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');
}

/* Check that the exception-stack region at the top of .bss is real RAM. */
static void cmd_excram(void)
{
    volatile u32 *base = (volatile u32 *)exc_stack;
    u32 n = (u32)(exc_stack_end - exc_stack) / 4u;
    u32 i, bad = 0u;

    out_str("exc_stack="); out_hex((u32)base);
    out_str(" words="); out_dec(n);
    out_ch('\n');
    for (i = 0; i < n; i++)
        base[i] = 0xa5a50000u | (i & 0xffffu);
    for (i = 0; i < n; i++) {
        if (base[i] != (0xa5a50000u | (i & 0xffffu))) {
            if (bad == 0u) {
                out_str("first bad ["); out_dec(i); out_str("]=");
                out_hex(base[i]); out_ch('\n');
            }
            bad++;
        }
    }
    out_str(bad ? "exc_stack: FAIL\n" : "exc_stack: OK\n");
}

/* SYSCALL through the real handler: a0=1, a1=0x1234, a2=0x5678 -> 0x68ac. */
static void cmd_syscall(void)
{
    u32 st = cp0_status();
    u32 r;

    cp0_write(12, st & ~1u);                /* no IRQs while ours is live */
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;

    r = do_syscall(1u, 0x1234u, 0x5678u);
    VSCRATCH[14] = 0xc0de0001u;             /* returned from syscall */
    exc_uninstall();
    VSCRATCH[15] = 0xc0de0002u;             /* uninstall done */
    cp0_write(12, st);

    out_str("syscall(1,0x1234,0x5678) = ");
    out_hex(r);
    out_str(r == 0x68acu ? "  OK\n" : "  FAIL\n");
    out_str("count="); out_dec(exc_count);
    out_str(" syscalls="); out_dec(exc_syscalls);
    out_str(" other="); out_dec(exc_other);
    out_ch('\n');
    out_str("cause="); out_hex(exc_last_cause);
    out_str(" epc="); out_hex(exc_last_epc);
    out_ch('\n');
}

/* Same syscall, but the handler completes it inline (no C dispatch).  If this
 * survives and cmd_syscall does not, the fault is in the jal/ABI path. */
static void cmd_syscall2(void)
{
    u32 st = cp0_status();
    u32 r;

    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 0u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;

    r = do_syscall(1u, 0x1234u, 0x5678u);
    VSCRATCH[14] = 0xc0de0001u;
    exc_uninstall();
    VSCRATCH[15] = 0xc0de0002u;
    cp0_write(12, st);

    out_str("syscall2(inline) = ");
    out_hex(r);
    out_str(r == 0x68acu ? "  OK\n" : "  FAIL\n");
}

/* Two exceptions in a row, with IE off so no timer/controller is involved.
 * If this hangs while cmd_syscall works, the fault is our exception re-entry,
 * not the timer. */
static void cmd_two(void)
{
    u32 st = cp0_status();
    u32 r1, r2;

    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;

    r1 = do_syscall(1u, 0x1111u, 0x2222u);
    r2 = do_syscall(1u, 0x3333u, 0x4444u);
    exc_uninstall();
    cp0_write(12, st);

    out_str("two syscalls: r1="); out_hex(r1);
    out_str(" r2="); out_hex(r2);
    out_str(" count="); out_dec(exc_count);
    out_str(" other="); out_dec(exc_other);
    out_ch('\n');
    out_str(r1 == 0x3333u && r2 == 0x7777u ? "two: OK\n" : "two: FAIL\n");
}

/* Software interrupt (Cause.IP0): proves interrupt dispatch, not just trap. */
static void cmd_swint(void)
{
    u32 st = cp0_status();
    u32 c;

    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;

    c = cp0_read(13);
    cp0_write(13, c | 0x100u);              /* raise IP0 */
    cp0_write(12, (st & ~0xff00u) | 0x0100u);   /* IM0 only, IE=0 */
    cp0_write(12, ((st & ~0xff00u) | 0x0100u) | 1u);  /* IE=1 -> taken */
    cp0_write(12, st & ~1u);                /* quiet again */

    out_str("irqs="); out_dec(exc_irqs);
    out_str(" swirqs="); out_dec(exc_swirqs);
    out_str(" count="); out_dec(exc_count);
    out_ch('\n');
    out_str("cause="); out_hex(exc_last_cause);
    out_str(" epc="); out_hex(exc_last_epc);
    out_ch('\n');

    exc_uninstall();
    cp0_write(12, st);
}

/* Read-only timer probe.  Writes NOTHING: the previous version re-enabled the
 * timer IRQ on the way out, which left a live unhandled source for the ROM
 * dispatcher (it only handles USB) and wedged the monitor.  Here we only
 * sample the registers twice so we can see whether the counter runs and what
 * the uptime register does.  Safe with interrupts on or off. */
static void cmd_timer(void)
{
    volatile u32 i;
    volatile u32 *alt = (volatile u32 *)0xa1a00020u;
    u32 a[16], b[16], c[16], d[16], e[16], f[16], k;

    for (k = 0; k < 16u; k++) { a[k] = TIM_BASE[k]; c[k] = IC_BASE[k]; e[k] = alt[k]; }
    for (i = 0; i < 400000u; i++) ;
    for (k = 0; k < 16u; k++) { b[k] = TIM_BASE[k]; d[k] = IC_BASE[k]; f[k] = alt[k]; }

    out_str("--- 0xa1a02000 first / second / diff ---\n");
    for (k = 0; k < 16u; k++) {
        out_hex(0xa1a02000u + k * 4u);
        out_str(": "); out_hex(a[k]);
        out_str(" "); out_hex(b[k]);
        out_str(" d="); out_hex(b[k] - a[k]);
        out_ch('\n');
    }
    out_str("--- 0xa1a01000 first / second / diff ---\n");
    for (k = 0; k < 16u; k++) {
        out_hex(0xa1a01000u + k * 4u);
        out_str(": "); out_hex(c[k]);
        out_str(" "); out_hex(d[k]);
        out_str(" d="); out_hex(d[k] - c[k]);
        out_ch('\n');
    }
    out_str("--- 0xa1a00020 first / second / diff ---\n");
    for (k = 0; k < 16u; k++) {
        out_hex(0xa1a00020u + k * 4u);
        out_str(": "); out_hex(e[k]);
        out_str(" "); out_hex(f[k]);
        out_str(" d="); out_hex(f[k] - e[k]);
        out_ch('\n');
    }
}

/* Interrupt-controller state, READ ONLY.  Writing +0x0c/-1, +0x14/1 or +0x28
 * outside a real interrupt handler wedged the monitor (the payload never
 * returned), so this command deliberately performs no writes at all.  The
 * RTOS only touches those registers from inside hal_IrqDispatch. */
static void cmd_ic(void)
{
    volatile u32 *c = IC_BASE;
    volatile u32 i;
    u32 a[12], b[12], k;

    for (k = 0; k < 12u; k++) a[k] = c[k];
    for (i = 0; i < 200000u; i++) ;
    for (k = 0; k < 12u; k++) b[k] = c[k];

    for (k = 0; k < 12u; k++) {
        out_hex(0xa1a01000u + k * 4u);
        out_str(": "); out_hex(a[k]);
        out_str(" "); out_hex(b[k]); out_ch('\n');
    }
}

/* Real tick, following the SDK exactly (hal_TimTickStart/Open/IrqHandler):
 *
 *   start:  *(0xa1a02000) = (period & 0xffffff) | 0x61000000
 *   enable: *(0xa1a0201c) = 1 ; *(0xa1a02018) = 1
 *   ack:    *(0xa1a02020) = status
 *   stop:   *(0xa1a02000) = 0
 *
 * The earlier wedge came from restoring the monitor's control value and then
 * re-enabling +0x18 with IE on.  Here the IRQ is masked on the way out and
 * never re-enabled; only then is the monitor's control value restored. */
/* ---- interrupt-driven clock service ---------------------------------- *
 * Starts a self-re-arming 100 Hz (or caller-chosen) tick.  The ISR acks the
 * timer and re-arms it, so time advances even while the caller blocks.  The
 * controller clear/EOI registers are never touched; that is what kept the
 * old ISR re-arm experiments from working.
 *
 * clk_start() installs the exception vector and leaves interrupts enabled.
 * clk_stop() stops the tick and restores the ROM monitor's baseline. */
void clk_start(u32 period)
{
    u32 st = cp0_status();

    if (period == 0u || period > 0x00ffffffu)
        period = 0x00000147u;                 /* 100 Hz */

    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();

    clk_period = period;
    clk_jiffies = 0u;
    irq_ic_mode = 2u;                         /* no IC clear/EOI */

    TIM_BASE[TIM_IRQDIS] = 1u;
    TIM_BASE[TIM_IRQCLR] = 1u;
    IC_BASE[9] = 4u;
    TIM_BASE[TIM_CTL] = 0x61000000u | period;
    TIM_BASE[TIM_IRQEN] = 1u;
    IC_BASE[8] = 4u;
    /* Baseline uptime must be read AFTER arming: reading the timer block
     * before the one-shot is started disarms it.  Interrupts are still off. */
    clk_up0 = TIM_BASE[TIM_UP];
    clk_running = 1u;

    cp0_write(12, (st & ~0xff00u) | 0xff00u | 1u);
}

void clk_stop(void)
{
    u32 st = cp0_status();

    cp0_write(12, st & ~1u);
    clk_running = 0u;
    TIM_BASE[TIM_CTL] = 0u;
    TIM_BASE[TIM_IRQDIS] = 1u;
    TIM_BASE[TIM_IRQCLR] = 1u;
    TIM_BASE[TIM_CTL] = 0x23000010u;          /* monitor baseline */
    TIM_BASE[TIM_IRQEN] = 1u;
    IC_BASE[8] = 5u;
    exc_uninstall();
    cp0_write(12, st);
}

u32 clk_get_jiffies(void)
{
    return clk_jiffies;
}

/* clkdemo <seconds>: run the interrupt clock and report jiffies vs uptime. */
static void cmd_clkdemo(u32 sec)
{
    u32 up1, want, up_limit;

    if (sec == 0u || sec > 60u)
        sec = 1u;
    want = sec * 100u;
    clk_start(0x147u);                 /* records clk_up0 before IE goes live */
    /* In-run telemetry (survives a stalled payload). */
    CLKRES[4] = clk_up0;
    CLKRES[5] = 0u;
    CLKRES[6] = clk_up0;
    CLKRES[7] = 0xc1c00002u;
    /* Wall-clock budget: a stalled tick must not spin forever.  Reading
     * +0x14 while the tick is live is safe (the ISR re-arms each tick). */
    up_limit = want * 0x147u * 3u + 0x8000u;
    while (clk_jiffies < want) {
        u32 up;
        TIM_BASE[2] = 0x00010000u;            /* watchdog keepalive */
        up = TIM_BASE[TIM_UP];
        CLKRES[6] = up;
        if ((u32)(up - clk_up0) > up_limit) {
            CLKRES[5] = 2u;                   /* uptime budget exhausted */
            break;
        }
    }
    if (clk_jiffies >= want)
        CLKRES[5] = 1u;                       /* reached target */
    clk_stop();
    up1 = TIM_BASE[TIM_UP];

    /* Persist results: USB can wedge during a clock run, and the monitor's
     * output buffer is volatile across resets. */
    VSCRATCH[56] = clk_jiffies;
    VSCRATCH[57] = clk_other;
    VSCRATCH[58] = clk_other_pend;
    VSCRATCH[59] = clk_other_cause;
    VSCRATCH[60] = up1 - clk_up0;
    VSCRATCH[61] = clk_up0;
    VSCRATCH[62] = up1;
    VSCRATCH[63] = 0xc1c00001u;

    out_str("clk jiffies="); out_dec(clk_jiffies);
    out_str(" want="); out_dec(want);
    out_str(" uptime_d="); out_dec(up1 - clk_up0);
    out_str(" ticks\n");
    if (up1 != clk_up0) {
        out_str("clk hz~");
        out_dec((clk_jiffies * 32768u) / (up1 - clk_up0));
        out_ch('\n');
    }
    if (clk_jiffies < want) {
        out_str("clk FAILED: tick stalled\n");
    }
    out_str("clk other="); out_dec(clk_other);
    out_str(" pend="); out_hex(clk_other_pend);
    out_str(" cause="); out_hex(clk_other_cause);
    out_ch('\n');
}

static void do_tick(u32 period, u32 target)
{
    u32 st = cp0_status();
    u32 pend = *IC_BASE;
    u32 orig = TIM_BASE[TIM_CTL];
    u32 timedout = 0u;
    volatile u32 k;

    if (period == 0u || period > 0x00ffffffu)
        period = TICK_PERIOD;
    tick_period = period;

    /* Optional baseline snapshot (reads only).  Off by default: the reads
     * themselves appear to disarm the one-shot on this hardware. */
    if (tick_snap) {
        for (k = 0u; k < 10u; k++) REGSNAP[k] = TIM_BASE[k];
        for (k = 0u; k < 12u; k++) REGSNAP[12u + k] = IC_BASE[k];
        REGSNAP[11] = st;
    }

    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;
    tick_count = 0u; tick_cause = 0u; tick_ip = 0u;
    tick_pend = 0u; tick_stat = 0u; tick_target = target;
    tick_min_d = 0xffffffffu; tick_max_d = 0u; tick_sum_d = 0u;
    for (k = 0u; k < 8u; k++) tick_ts[k] = 0u;

    tick_pend = pend;
    VSCRATCH[23] = pend;

    TIM_BASE[TIM_IRQDIS] = 1u;                    /* masked before touching */
    TIM_BASE[TIM_IRQCLR] = 1u;                    /* ack (SDK writes 1)     */
    VSCRATCH[28] = 0x71300100u;                   /* before IC +0x24        */
    IC_BASE[9] = 4u;                              /* +0x24 disable TCU src  */
    VSCRATCH[29] = 0x71300101u;                   /* after IC +0x24         */
    VSCRATCH[19] = 0x71300001u;
    TIM_BASE[TIM_CTL] = tick_ctrl | period;       /* start (mode selectable) */
    VSCRATCH[20] = orig;
    TIM_BASE[TIM_IRQEN] = 1u;                     /* enable IRQ             */
    VSCRATCH[30] = 0x71300102u;                   /* before IC +0x20        */
    IC_BASE[8] = 4u;                              /* +0x20 enable TCU src 2 */
    VSCRATCH[31] = 0x71300103u;                   /* after IC +0x20         */
    tick_prev_up = TIM_BASE[TIM_UP];              /* delta baseline         */

    cp0_write(12, (st & ~0xff00u) | 0xff00u | 1u);      /* IE=1, IM=all */
    VSCRATCH[21] = 0x71300002u;                   /* IE is live            */

    /* Re-arm from thread context once per tick, exactly like the RTOS:
     * the ISR stops the one-shot timer, the main loop restarts it.
     *
     * The one-shot period is counted in the same 32.768 kHz domain as
     * +0x14, so the SDK's 0x8000 is a full second.  A fixed loop-count
     * deadline is wrong: it expires before a 1 s tick.  Wait on uptime,
     * but also detect a frozen uptime (which happens if the restart is
     * missed) with an iteration stall counter. */
    {
    u32 total_start = TIM_BASE[TIM_UP];
    /* Hard cap for the whole operation.  Without this, a too-fast period can
     * deliver each tick late enough that every wait nearly expires, and a
     * 400-tick request takes many minutes while kicking the watchdog. */
    u32 total_cap = tick_target * tick_period * 3u + 0x8000u;

    while (tick_count < tick_target) {
        u32 prev = tick_count;
        u32 start = TIM_BASE[TIM_UP];
        u32 last = start;
        u32 stall = 0u;

        u32 limit = 4u * tick_period;

        if (limit < 0x10000u)
            limit = 0x10000u;                     /* >= ~2 s at 32.768 kHz */

        if ((u32)(start - total_start) > total_cap) {
            timedout = 3u;                        /* over overall budget */
            break;
        }

        while (tick_count == prev) {
            u32 up;

            TIM_BASE[2] = 0x00010000u;            /* watchdog keepalive */
            up = TIM_BASE[TIM_UP];
            if (up != last) {
                last = up;
                stall = 0u;
            } else if (++stall > 4000000u) {
                timedout = 2u;                    /* uptime frozen */
                break;
            }
            if ((u32)(up - start) > limit) {
                timedout = 1u;
                break;
            }
        }
        if (tick_count == prev)
            break;                                /* timed out waiting */
        timedout = 0u;
        if (!tick_auto && !tick_rearm_isr && tick_count < tick_target) {
            TIM_BASE[TIM_CTL] = tick_ctrl | tick_period;    /* restart */
            VSCRATCH[46] = tick_count;
        }
    }
    }
    VSCRATCH[22] = 0x71300003u;                   /* loop done             */
    VSCRATCH[55] = timedout;

    /* Cleanup with IE still off: stop our one-shot, mask its IRQ and the
     * controller source, then restore the monitor's vector.  The ISR already
     * cleared controller pending and EOI'd every tick, so no stray source is
     * left for the ROM dispatcher.  (This exact sequence is what let tick/
     * tick3 return reliably.) */
    cp0_write(12, st & ~1u);
    TIM_BASE[TIM_CTL] = 0u;
    TIM_BASE[TIM_IRQDIS] = 1u;
    TIM_BASE[TIM_IRQCLR] = 1u;
    /* Drop any latched timer pending bit before the ROM dispatcher gets IE
     * back; otherwise it takes a source it does not handle and self-loops. */
    if (irq_ic_mode != 2u) {
        IC_BASE[3] = 0x400u;
        IC_BASE[5] = 1u;
    }

    /* Restore the ROM monitor's timer/controller state.  Measured baseline on
     * a fresh boot: TIM+0x00 = 0x23000010, TIM IRQ mask enabled (+0x18 -> 1),
     * controller source mask IC+0x20 = 5 (bit0 TCU + bit2 FINT).  Disabling
     * either one makes the monitor's USB die a second or two after return, so
     * put both back.  We deliberately do not read them first: reads of this
     * live block appear to stop the next one-shot from firing. */
    TIM_BASE[TIM_CTL] = orig;
    TIM_BASE[TIM_IRQEN] = 1u;
    IC_BASE[8] = 5u;

    exc_uninstall();

    /* Optional hand-back snapshot (reads only, IE still off). */
    if (tick_snap) {
        for (k = 0u; k < 10u; k++) REGSNAP[24u + k] = TIM_BASE[k];
        for (k = 0u; k < 12u; k++) REGSNAP[36u + k] = IC_BASE[k];
    }

    cp0_write(12, st);

    /* Persist results in PSRAM: .bss is cleared by the next payload run. */
    VSCRATCH[24] = tick_count;
    VSCRATCH[25] = tick_stat;
    VSCRATCH[26] = tick_cause;
    VSCRATCH[27] = tick_ip;
    for (k = 0u; k < 8u; k++) VSCRATCH[32u + k] = tick_ts[k];
    VSCRATCH[52] = tick_min_d;
    VSCRATCH[53] = tick_max_d;
    VSCRATCH[54] = tick_sum_d;

    if (tick_quiet)
        return;

    out_str("ticks="); out_dec(tick_count);
    out_str(" irqs="); out_dec(exc_irqs);
    out_str(" period="); out_hex(tick_period);
    out_str(" to="); out_dec(VSCRATCH[55]);
    out_str(" cause="); out_hex(tick_cause);
    out_str(" ip="); out_hex(tick_ip);
    out_str(" pend="); out_hex(tick_pend);
    out_str(" stat="); out_hex(tick_stat);
    out_ch('\n');
    out_str("dt min="); out_hex(tick_min_d);
    out_str(" max="); out_hex(tick_max_d);
    out_str(" sum="); out_hex(tick_sum_d);
    out_ch('\n');
    out_str("ts:");
    for (k = 0u; k < 8u; k++) { out_ch(' '); out_hex(tick_ts[k]); }
    out_ch('\n');
}

/* Default tick commands use the no-controller-write policy: the timer ack
 * (+0x20) deasserts the level on its own, and writing IC +0x0c/+0x14 kills
 * the ROM monitor's USB.  tickb/tickf exist to compare the other policies. */
static void cmd_tick(void)  { irq_ic_mode = 2u; do_tick(TICK_PERIOD, 1u); }
static void cmd_tick2(void) { irq_ic_mode = 2u; do_tick(TICK_PERIOD, 2u); }
static void cmd_tick3(void) { irq_ic_mode = 2u; do_tick(TICK_PERIOD, 3u); }
static void cmd_tick10(void)  { irq_ic_mode = 2u; do_tick(TICK_PERIOD, 10u); }
static void cmd_tick100(void) { irq_ic_mode = 2u; do_tick(TICK_PERIOD, 100u); }
/* tickp <period-hex> <count> : test a shorter one-shot period.  At the
 * 32.768 kHz uptime rate, 0x147 gives ~10 ms (100 Hz), 0x51 ~2.5 ms. */
static void cmd_tickp(u32 period, u32 count)
{
    irq_ic_mode = 2u;
    do_tick(period, count);
}

/* Free-running clocksource.  TIM+0x14 advances at ~32.768 kHz independent of
 * the IRQ; it is the monitor's uptime counter.  Reading just this register is
 * safe (the tick wait loops do it continuously), unlike reading the control
 * block before arming.  Wraps every ~36 h. */
static u32 clk_ticks(void)
{
    return TIM_BASE[TIM_UP];
}

static u32 clk_ticks_to_ms(u32 t)
{
    return (t / 32768u) * 1000u + ((t % 32768u) * 1000u) / 32768u;
}

/* uptime: print the clocksource and its value in ms. */
static void cmd_uptime(void)
{
    u32 t = clk_ticks();

    out_str("uptime ticks="); out_hex(t);
    out_str(" ms="); out_dec(clk_ticks_to_ms(t));
    out_str(" s="); out_dec(t / 32768u);
    out_ch('\n');
}

/* sleepms <n>: busy-wait on the clocksource, watchdog-fed.  Does not touch
 * the timer control/interrupt path, so it is safe to run repeatedly. */
static void cmd_sleepms(u32 ms)
{
    u32 start = clk_ticks();
    u32 want = (ms & 0xffffu) * 32768u / 1000u;
    u32 last = start;
    u32 stall = 0u;

    while ((u32)(clk_ticks() - start) < want) {
        u32 now;

        TIM_BASE[2] = 0x00010000u;              /* watchdog keepalive */
        now = clk_ticks();
        if (now != last) {
            last = now;
            stall = 0u;
        } else if (++stall > 4000000u) {
            out_str("sleep: clocksource stalled\n");
            return;
        }
    }
    out_str("slept ticks="); out_hex((u32)(clk_ticks() - start));
    out_str(" ms="); out_dec(ms);
    out_ch('\n');
}

/* tickisr <period> <count>: re-arm the one-shot from inside the ISR (after
 * the timer ack) instead of from the thread loop.  This is the shape a kernel
 * wants: ticks continue even when the interrupted context blocks. */
static void cmd_tickisr(u32 period, u32 count)
{
    u32 old = tick_rearm_isr;

    tick_rearm_isr = 1u;
    irq_ic_mode = 2u;
    do_tick(period, count);
    tick_rearm_isr = old;
}

/* tickm <ctrl-hex> <period-hex> <count>: try a control-mode word for +0x00.
 * bit30 (0x40000000) set = the SDK one-shot; clear = assume auto-reload and
 * do not stop/re-arm it from software.  The monitor runs 0x23000010. */
static void cmd_tickm(u32 ctrl, u32 period, u32 count)
{
    u32 old_ctrl = tick_ctrl;
    u32 old_auto = tick_auto;

    tick_ctrl = ctrl;
    tick_auto = (ctrl & 0x40000000u) ? 0u : 1u;
    irq_ic_mode = 2u;
    do_tick(period, count);
    tick_ctrl = old_ctrl;
    tick_auto = old_auto;
}

/* Test a controller-ack policy:
 *   tickq: never write IC +0x0c/+0x14 (only the timer ack +0x20)
 *   tickb: clear only the timer bit (0x400) then EOI
 * Both are single/few ticks so a failed policy costs one watchdog cycle. */
static void cmd_tickq(u32 period, u32 count)
{
    u32 old = irq_ic_mode;
    irq_ic_mode = 2u;
    do_tick(period, count);
    irq_ic_mode = old;
}

static void cmd_tickb(u32 period, u32 count)
{
    u32 old = irq_ic_mode;
    irq_ic_mode = 1u;
    do_tick(period, count);
    irq_ic_mode = old;
}

/* Period scan: one tick per candidate, recording whether the interrupt
 * arrived.  Results at 0xa2683600, four words per entry:
 *   {period, ticks, uptime_delta, timedout}
 * At 32.768 kHz, 0x147 ~ 10 ms (100 Hz) and 0x8000 is 1 s. */
#define SCANRES ((volatile u32 *)0xa2683600u)
static void cmd_tickscan(void)
{
    static const u32 periods[] = {
        0x8000u, 0x4000u, 0x2000u, 0x1000u, 0x0800u, 0x0600u, 0x0400u,
        0x0300u, 0x0200u, 0x0147u, 0x0100u, 0x0080u, 0x0040u
    };
    u32 i;

    tick_quiet = 1u;
    for (i = 0u; i < sizeof(periods) / sizeof(periods[0]); i++) {
        u32 p = periods[i];

        irq_ic_mode = 2u;
        do_tick(p, 1u);
        SCANRES[i * 4u + 0u] = p;
        SCANRES[i * 4u + 1u] = tick_count;
        SCANRES[i * 4u + 2u] = tick_sum_d;
        SCANRES[i * 4u + 3u] = VSCRATCH[55];
    }
    tick_quiet = 0u;
    out_str("scan done\n");
}

/* Sustained clockevent experiments.  The one-shot timer is a "start, ack,
 * stop" device in the SDK; these modes find out which restart context the
 * hardware actually honours:
 *
 *   mode 1: leave the counter running, re-enable IRQ + controller source
 *   mode 2: stop in the ISR, restart in the ISR after clear + EOI
 *   mode 3: restart in the ISR after clear + EOI (no stop)
 *   mode 4: stop in the ISR, restart from thread context (SDK scheduler style)
 *   mode 5: like 1, but clear only the timer pending bit (0x400), not all
 *
 * Results also go to SOAKRES (0xa2683400) so a watchdog reset after return
 * cannot hide them.  Progress goes to VSCRATCH[24]/[25] every tick.
 */
static void soak_reset(u32 mode, u32 target)
{
    soak_mode = mode;
    soak_n = 0u;
    soak_target = target;
    soak_cap = target * 4u + 64u;
    soak_last = 0u;
    soak_min = 0xffffffffu;
    soak_max = 0u;
    soak_sum = 0u;
    soak_up0 = 0u;
    soak_err = 0u;
    soak_over = 0u;
    soak_cause = 0u;
    soak_ip = 0u;
    soak_ctl_after = 0u;
}

static void soak_arm(void)
{
    TIM_BASE[TIM_IRQDIS] = 1u;
    TIM_BASE[TIM_IRQCLR] = 1u;
    IC_BASE[9] = 4u;                              /* disable TCU src 2 */
    TIM_BASE[TIM_CTL] = 0x61000000u | TICK_PERIOD;
    TIM_BASE[TIM_IRQEN] = 1u;
    IC_BASE[8] = 4u;                              /* enable TCU src 2 */
}

static void soak_disarm(void)
{
    TIM_BASE[TIM_CTL] = 0u;
    TIM_BASE[TIM_IRQDIS] = 1u;
    TIM_BASE[TIM_IRQCLR] = 1u;
    IC_BASE[9] = 4u;
}

static void soak_wait(u32 mode, u32 target, u32 up0)
{
    /* Bound each tick wait in loop iterations, not only in uptime: mode 4
     * stops the timer, and the uptime counter stops with it, so an uptime-only
     * deadline would never fire.  The 4M bound mirrors the proven do_tick. */
    while (soak_n < target && soak_err == 0u) {
        u32 prev = soak_n;
        u32 i;

        for (i = 0u; i < 4000000u && soak_n == prev && soak_err == 0u; i++) {
            TIM_BASE[2] = 0x00010000u;            /* watchdog keepalive */
            if ((i & 0xfffffu) == 0u &&
                (u32)(TIM_BASE[TIM_UP] - up0) > (target + 8u) * TICK_PERIOD) {
                soak_err = 3u;
                break;
            }
        }
        if (soak_err != 0u)
            break;
        if (soak_n == prev) {
            soak_err = 4u;                        /* no tick within the bound */
            break;
        }
        if (mode == 4u && soak_n < target) {
            TIM_BASE[TIM_CTL] = 0x61000000u | TICK_PERIOD;
            soak_ctl_after = TIM_BASE[TIM_CTL];
        }
    }
}

static void soak_run(u32 mode, u32 target)
{
    u32 st = cp0_status();
    u32 up0;

    soak_reset(mode, target);
    irq_free = 2u;
    soak_arm();
    up0 = TIM_BASE[TIM_UP];
    cp0_write(12, (st & ~0xff00u) | 0xff00u | 1u);
    soak_wait(mode, target, up0);
    cp0_write(12, st & ~1u);
    soak_disarm();
    irq_free = 0u;

    VSCRATCH[24] = soak_n;
    VSCRATCH[25] = TIM_BASE[TIM_UP];
    VSCRATCH[26] = soak_cause;
    VSCRATCH[40] = soak_n;
    VSCRATCH[41] = soak_err;
    VSCRATCH[42] = soak_cause;
    VSCRATCH[43] = soak_ip;
    VSCRATCH[44] = soak_min;
    VSCRATCH[45] = soak_max;
    VSCRATCH[46] = soak_sum;
    VSCRATCH[47] = soak_over;
}

static void soak_save(u32 mode, u32 elapsed)
{
    u32 *r = (u32 *)SOAKRES + (mode & 15u) * 8u;

    r[0] = soak_n;
    r[1] = soak_err;
    r[2] = soak_min;
    r[3] = soak_max;
    r[4] = soak_sum;
    r[5] = soak_ctl_after;
    r[6] = exc_irqs;
    r[7] = elapsed;
}

static void soak_print(void)
{
    out_str("m"); out_dec(soak_mode);
    out_str(" n="); out_dec(soak_n);
    out_str("/"); out_dec(soak_target);
    out_str(" err="); out_dec(soak_err);
    out_str(" over="); out_dec(soak_over);
    out_str(" irq="); out_dec(exc_irqs);
    out_str(" ctl="); out_hex(soak_ctl_after);
    out_str(" cause="); out_hex(soak_cause);
    out_ch('\n');
    out_str("  dt "); out_hex(soak_min);
    out_str(" "); out_hex(soak_max);
    out_str(" "); out_hex(soak_sum);
    out_ch('\n');
}

/* soak <n>            mode 3 with n ticks
 * soakm <mode> <n>    one mode
 * soakall [n]         modes 1..5, n ticks each (default 5)
 */
static void cmd_soak(u32 target)
{
    u32 st;

    if (target == 0u || target > 4096u)
        target = 20u;

    st = cp0_status();
    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;
    soak_run(3u, target);
    exc_uninstall();
    cp0_write(12, st);
    soak_save(3u, 0u);
    soak_print();
}

static void cmd_soakm(u32 mode, u32 target)
{
    u32 st, up0;

    if (mode == 0u || mode > 5u) mode = 3u;
    if (target == 0u || target > 4096u) target = 20u;

    st = cp0_status();
    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;
    up0 = TIM_BASE[TIM_UP];
    soak_run(mode, target);
    exc_uninstall();
    cp0_write(12, st);
    soak_save(mode, (u32)(TIM_BASE[TIM_UP] - up0));
    soak_print();
}

static void cmd_soakall(u32 target)
{
    u32 st, m, up0;

    if (target == 0u || target > 256u) target = 5u;

    st = cp0_status();
    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();

    for (m = 1u; m <= 5u; m++) {
        exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;
        up0 = TIM_BASE[TIM_UP];
        soak_run(m, target);
        soak_save(m, (u32)(TIM_BASE[TIM_UP] - up0));
        soak_print();
    }

    exc_uninstall();
    cp0_write(12, st);
    out_str("saved to 0xa2683400\n");
}

/* Fixed-window diagnostic: count and timestamp every timer interrupt while
 * re-arming in the ISR.  Kicks the watchdog inside the loop so a hang becomes
 * a reset instead of a permanent wedge.  Quiesces exactly like cmd_tick. */
static void cmd_irqtest(void)
{
    u32 st = cp0_status();
    volatile u32 i, k;

    cp0_write(12, st & ~1u);
    page_spy_disarm6();
    exc_mode = 1u;
    exc_install();
    exc_count = exc_syscalls = exc_irqs = exc_swirqs = exc_other = 0;
    irq_free = 1u; it_irqs = 0u; it_cause = 0u; it_pend = 0u;
    for (k = 0u; k < 16u; k++) it_up[k] = 0u;
    tick_count = 0u; tick_target = 0u;

    TIM_BASE[TIM_IRQDIS] = 1u;
    TIM_BASE[TIM_IRQCLR] = 1u;
    IC_BASE[9] = 4u;                        /* disable TCU src */
    TIM_BASE[TIM_CTL] = 0x61000000u | TICK_PERIOD;
    TIM_BASE[TIM_IRQEN] = 1u;
    IC_BASE[8] = 4u;                        /* enable TCU src 2 */
    cp0_write(12, (st & ~0xff00u) | 0xff00u | 1u);   /* IE=1, IM=all */

    for (k = 0u; k < 16u; k++) {
        u32 prev = it_irqs;
        TIM_BASE[TIM_CTL] = 0x61000000u | TICK_PERIOD;  /* re-arm in thread */
        for (i = 0; i < 4000000u && it_irqs == prev; i++) {
            if ((i & 0xfffffu) == 0u)
                TIM_BASE[2] = 0x00010000u;      /* kick watchdog */
        }
        if (it_irqs == prev)
            break;
    }

    cp0_write(12, st & ~1u);
    TIM_BASE[TIM_IRQDIS] = 1u;
    TIM_BASE[TIM_IRQCLR] = 1u;
    TIM_BASE[TIM_CTL] = 0u;
    IC_BASE[9] = 4u;
    irq_free = 0u;
    exc_uninstall();
    cp0_write(12, st);

    VSCRATCH[43] = it_irqs;
    VSCRATCH[44] = it_cause;
    VSCRATCH[45] = it_pend;
    for (k = 0u; k < 16u; k++) VSCRATCH[48u + k] = it_up[k];

    out_str("irqs="); out_dec(it_irqs);
    out_str(" cause="); out_hex(it_cause);
    out_str(" pend="); out_hex(it_pend);
    out_ch('\n');
    out_str("up:");
    for (k = 0u; k < 16u; k++) { out_ch(' '); out_hex(it_up[k]); }
    out_ch('\n');
}

#define VEC_STUB_WORDS   4u

/* Drop a 4-word trampoline at every plausible MIPS-I / MIPS32 vector slot.
 * The trampoline jumps to vec_handler, which already lives in the loaded
 * payload's .text (uncached PSRAM).  All writes go through KSEG1 so they
 * bypass the D-cache. */
/* Install the trampoline at an explicit physical base + offset, via KSEG1. */
static void vec_report(void);

static void vec_put(u32 phys_base, u32 off)
{
    u32 haddr = (u32)vec_handler;
    volatile u32 *s = (volatile u32 *)(0xa0000000u | (phys_base + off));

    s[0] = 0x3c0a0000u | ((haddr >> 16) & 0xffffu);  /* lui t2,hi */
    s[1] = 0x354a0000u | (haddr & 0xffffu);          /* ori t2,t2,lo */
    s[2] = 0x01400008u;                              /* jr t2 */
    s[3] = 0u;
}

/* Hypothesis: the XCPU general exception vector is a non-standard offset
 * inside the monitor image (the handler there starts at image offset
 * 0x4c00).  Try both the live PSRAM mapping and the intsram copy. */
static void cmd_vec4c(void)
{
    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after;

    xcpu_cache_flush();
    vec_put(0x02000000u, 0x4c00u);   /* 0x80004c00 in the live mapping */
    vec_put(0x01c00000u, 0x4c00u);   /* 0x81c04c00 intsram copy */
    vec_put(0x02000000u, 0x4b80u);
    vec_put(0x02000000u, 0x4c80u);
    xcpu_cache_flush();

    out_str("vec4c installed, taking syscall...\n");

    cp0_write(12, cp0_status() & ~1u);
    vec_trigger();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

/* The real internal SRAM is at physical 0x01c00000 (KSEG1 0xa1c00000),
 * which is where the monitor actually runs.  Install the trampolines there
 * and take a syscall. */
static void cmd_vecsram(void)
{
    static const u32 offs[] = { 0x000u, 0x080u, 0x100u, 0x180u, 0x200u, 0x380u, 0x400u };
    u32 i;

    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after;

    xcpu_cache_flush();
    for (i = 0; i < sizeof(offs) / sizeof(offs[0]); i++)
        vec_put(0x01c00000u, offs[i]);
    xcpu_cache_flush();

    out_str("vecsram installed, taking syscall...\n");

    cp0_write(12, cp0_status() & ~1u);
    vec_trigger();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

/* Scan a grid of 0x80-spaced offsets in the PSRAM-mapped low window
 * (0x80000000 -> physical 0x02000000).  If the core uses a non-standard
 * general-exception offset, one of these will catch it. */
static void cmd_vecgrid(void)
{
    u32 off;

    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after;

    xcpu_cache_flush();
    for (off = 0; off <= 0x800u; off += 0x80u)
        vec_put(0x02000000u, off);
    xcpu_cache_flush();

    out_str("vecgrid installed, taking syscall...\n");

    cp0_write(12, cp0_status() & ~1u);
    vec_trigger();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

static void probe_word(const char *label, u32 addr)
{
    out_str(label);
    out_hex(addr);
    out_str(" = ");
    out_hex(*(volatile u32 *)addr);
    out_ch('\n');
}

/* Read original, write magic, read back, restore original.  All accesses go
 * through the exact address given, so the caller should pass KSEG1 aliases to
 * bypass the D-cache. */
static void probe_writable(u32 addr, u32 magic)
{
    volatile u32 *p = (volatile u32 *)addr;
    u32 orig = *p;
    u32 rb, rb2;

    *p = magic;
    rb = *p;
    *p = orig;
    rb2 = *p;

    out_str("wtest ");
    out_hex(addr);
    out_str(": orig=");
    out_hex(orig);
    out_str(" rb=");
    out_hex(rb);
    out_str(" restore=");
    out_hex(rb2);
    out_ch('\n');
}

/* Pure read-only dump of the SRAM window where the RTOS puts its exception
 * handler.  No writes anywhere, so this cannot disturb a vector slot. */
static void cmd_sramvec(void)
{
    u32 a, i;

    out_str("== SRAM 0xa1c00100..0xa1c002c0 (read-only) ==\n");
    for (a = 0xa1c00100u; a < 0xa1c002c0u; a += 16u) {
        out_str("  ");
        out_hex(a);
        out_str(":");
        for (i = 0; i < 4u; i++) {
            out_ch(' ');
            out_hex(*(volatile u32 *)(a + i * 4u));
        }
        out_ch('\n');
    }
    out_str("done\n");
}

/* Read-only dump of the XCPU debug page-protect block.  The RTOS arms a
 * write-watch on 0x81c00280..0x81c00430 (region 6), which is very likely why
 * writing the vector slot resets the phone: the watch fires, the break
 * vectors to 0x81c00280, and the stale RTOS handler watchdog-resets. */
static void cmd_ppread(void)
{
    u32 a, i;

    out_str("== 0xa1a0c000 page-protect ==\n");
    for (a = 0xa1a0c000u; a < 0xa1a0c100u; a += 16u) {
        out_str("  ");
        out_hex(a);
        out_str(":");
        for (i = 0; i < 4u; i++) {
            out_ch(' ');
            out_hex(*(volatile u32 *)(a + i * 4u));
        }
        out_ch('\n');
    }
    out_str("mask: ");
    out_hex(*(volatile u32 *)0xa1a0c000u);
    out_str("\nregion6: ");
    out_hex(*(volatile u32 *)0xa1a0c070u);
    out_ch(' ');
    out_hex(*(volatile u32 *)0xa1a0c074u);
    out_str("\ndone\n");
}

/* Disable every page-spy watchpoint by zeroing the enable mask. */
static void cmd_ppoff(void)
{
    volatile u32 *pp = (volatile u32 *)0xa1a0c000u;
    VSCRATCH[7] = 0x11111111u;   /* marker: about to write */
    *pp = 0u;                    /* disarm all watchpoints */
    VSCRATCH[7] = 0x22222222u;   /* marker: write returned */
    out_str("page-spy disabled\n");
}

/* Disarm region 6 (0x81c00280..0x81c00660) and, only if bit 6 actually
 * clears, try a single-word write to the vector slot with IRQs off.
 *
 * The block reads back as:
 *   0xa1a0c000 = 0x3ce   (enable bitmap; write-1-to-set?)
 *   0xa1a0c004 = 0       (maybe write-1-to-clear)
 *   0xa1a0c008 = 0x3ce   (mirror)
 * So first try a plain-RW clear at +0, then a clear-bit write at +4.
 * Step markers in VSCRATCH survive a reset. */
static void cmd_ppclr6(void)
{
    volatile u32 *mask = (volatile u32 *)0xa1a0c000u;
    volatile u32 *clr  = (volatile u32 *)0xa1a0c004u;
    volatile u32 *v    = (volatile u32 *)0xa1c00280u;
    u32 m0, m4, m8, ov, st, a0, a8;

    VSCRATCH[3] = 0u; VSCRATCH[4] = 0u; VSCRATCH[5] = 0u;
    VSCRATCH[6] = 0u; VSCRATCH[7] = 0u; VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;

    st = cp0_status();
    cp0_write(12, st & ~1u);          /* interrupts off */
    VSCRATCH[3] = 1u;

    m0 = *mask; m4 = *clr; m8 = mask[2]; ov = v[0];
    VSCRATCH[4] = m0; VSCRATCH[5] = m4; VSCRATCH[7] = m8;
    VSCRATCH[3] = 2u;

    out_str("before m0="); out_hex(m0);
    out_str(" m4="); out_hex(m4);
    out_str(" m8="); out_hex(m8); out_ch('\n');

    /* Attempt 1: plain read/write register -> clear only bit 6. */
    *mask = m0 & ~0x40u;
    VSCRATCH[3] = 3u;
    a0 = *mask; a8 = mask[2];
    VSCRATCH[1] = a0; VSCRATCH[2] = a8;
    out_str("rwclear m0="); out_hex(a0); out_str(" m8="); out_hex(a8); out_ch('\n');

    /* Attempt 2: dedicated write-1-to-clear register at +4. */
    if ((a0 & 0x40u) != 0u) {
        *clr = 0x40u;
        VSCRATCH[3] = 4u;
        a0 = *mask; a8 = mask[2];
        VSCRATCH[1] = a0; VSCRATCH[2] = a8;
        out_str("clrreg  m0="); out_hex(a0); out_str(" m8="); out_hex(a8); out_ch('\n');
    }

    /* Only touch the vector slot if the watch bit is genuinely gone. */
    if ((a0 & 0x40u) == 0u) {
        VSCRATCH[3] = 5u;
        v[0] = 0x12345678u;
        VSCRATCH[3] = 6u;
        VSCRATCH[6] = v[0];
        VSCRATCH[3] = 7u;
        v[0] = ov;
        xcpu_cache_flush();
        out_str("readback "); out_hex(VSCRATCH[6]); out_ch('\n');
    } else {
        VSCRATCH[3] = 8u;
        out_str("region6 still enabled\n");
    }

    cp0_write(12, st);
    VSCRATCH[3] = 9u;
}

static void cmd_vscratch(void)
{
    u32 i;
    out_str("VSCRATCH:");
    for (i = 0; i < 16u; i++) {
        out_ch(' ');
        out_hex(VSCRATCH[i]);
    }
    out_ch('\n');
}

/* Decoded Status/Cause/EPC with the MIPS-I mfc0 delay honoured. */
static void cmd_stat(void)
{
    u32 v = cp0_status();

    out_str("Status: ");
    out_hex(v);
    out_ch('\n');
    out_str("  IE=");
    out_dec(v & 1u);
    out_str(" EXL=");
    out_dec((v >> 1) & 1u);
    out_str(" ERL=");
    out_dec((v >> 2) & 1u);
    out_str(" BEV=");
    out_dec((v >> 22) & 1u);
    out_ch('\n');
    out_str("Cause: ");
    out_hex(cp0_read(13));
    out_ch('\n');
    out_str("EPC:   ");
    out_hex(cp0_read(14));
    out_ch('\n');
}

/* Disarm the page-spy, write the stub at 0x81c00280, read it back, restore.
 * No syscall: this isolates "is the vector slot writable" from "where does
 * the exception actually go". */
static void cmd_vecwtest(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    volatile u32 *pp = (volatile u32 *)0xa1a0c000u;
    u32 orig[4], i;

    *pp = 0u;                    /* disarm page-spy */
    for (i = 0; i < 4u; i++) orig[i] = v[i];

    out_str("orig:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(orig[i]); }
    out_ch('\n');

    xcpu_cache_flush();
    vec_put(0x01c00000u, 0x280u);
    xcpu_cache_flush();

    out_str("readback:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');

    for (i = 0; i < 4u; i++) v[i] = orig[i];
    xcpu_cache_flush();

    out_str("restored:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');
}

/* Single-word vector write with IRQs off, no syscall.  Discriminates
 * "slot writable" from "watch fires on write". */
static void cmd_vecw1(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    u32 ov, st;

    VSCRATCH[3] = 0u; VSCRATCH[1] = 0u; VSCRATCH[4] = 0u;

    st = cp0_status();
    cp0_write(12, st & ~1u);
    VSCRATCH[3] = 1u;

    ov = v[0];
    VSCRATCH[4] = ov;
    VSCRATCH[3] = 2u;

    v[0] = 0x12345678u;
    VSCRATCH[3] = 3u;
    VSCRATCH[1] = v[0];
    VSCRATCH[3] = 4u;

    v[0] = ov;
    xcpu_cache_flush();
    VSCRATCH[3] = 5u;

    cp0_write(12, st);
    VSCRATCH[3] = 6u;

    out_str("orig "); out_hex(VSCRATCH[4]);
    out_str(" readback "); out_hex(VSCRATCH[1]); out_ch('\n');
}

/* Disarm, install the stub, then CALL 0x81c00280 directly (no exception).
 * Proves the stub/handler/return path works from that exact address. */
static void cmd_veccall280(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    volatile u32 *pp = (volatile u32 *)0xa1a0c000u;
    u32 orig[4], i;
    void (*fn)(void) = (void (*)(void))0xa1c00280u;

    *pp = 0u;
    for (i = 0; i < 4u; i++) orig[i] = v[i];

    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after_plain;

    xcpu_cache_flush();
    vec_put(0x01c00000u, 0x280u);
    xcpu_cache_flush();

    out_str("calling 0x81c00280...\n");
    fn();

    out_str("returned, magic ");
    out_hex(VSCRATCH[2]);
    out_ch('\n');

    for (i = 0; i < 4u; i++) v[i] = orig[i];
    xcpu_cache_flush();
}
static void cmd_vecbev0(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    volatile u32 *pp = (volatile u32 *)0xa1a0c000u;
    u32 orig[4], i;

    VSCRATCH[3] = 0u;
    VSCRATCH[4] = 0u;
    VSCRATCH[5] = 0u;
    VSCRATCH[7] = 0u;

    *pp = 0u;                    /* disarm page-spy */
    VSCRATCH[3] = 1u;

    for (i = 0; i < 4u; i++) orig[i] = v[i];
    VSCRATCH[3] = 2u;

    xcpu_cache_flush();
    vec_put(0x01c00000u, 0x280u);
    xcpu_cache_flush();
    VSCRATCH[3] = 3u;
    VSCRATCH[7] = v[0];

    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after;

    cp0_write(12, 0x0000ff00u);  /* BEV=0 EXL=0 ERL=0 IE=0 IM=0xff */
    VSCRATCH[3] = 4u;
    VSCRATCH[4] = cp0_status();

    vec_trigger();
    VSCRATCH[3] = 5u;

    cp0_write(12, 0x0000ff01u);

    for (i = 0; i < 4u; i++) v[i] = orig[i];
    xcpu_cache_flush();
    VSCRATCH[3] = 6u;

    vec_report();
    out_str("step: ");
    out_dec(VSCRATCH[3]);
    out_ch('\n');
    out_str("status after set: ");
    out_hex(VSCRATCH[4]);
    out_ch('\n');
    out_str("readback: ");
    out_hex(VSCRATCH[7]);
    out_ch('\n');
}

/* Full vector test with progress markers in VSCRATCH[3], so a reset still
 * leaves a trail.  Disarms the page-spy first, then installs the stub at
 * 0x81c00280 and takes a real syscall. */
static void cmd_vec280x(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    volatile u32 *pp = (volatile u32 *)0xa1a0c000u;
    u32 orig[4], i, st;

    VSCRATCH[3] = 0u;
    VSCRATCH[4] = 0u;
    VSCRATCH[5] = 0u;
    VSCRATCH[7] = 0u;

    st = cp0_status();
    cp0_write(12, st & ~1u);
    VSCRATCH[3] = 1u;

    VSCRATCH[4] = *pp;          /* snapshot the enable mask */
    VSCRATCH[3] = 2u;

    page_spy_disarm6();         /* clear bit 6: unwatch 0x81c00280 */
    VSCRATCH[3] = 3u;
    VSCRATCH[5] = *pp;

    for (i = 0; i < 4u; i++) orig[i] = v[i];
    VSCRATCH[3] = 4u;

    xcpu_cache_flush();
    vec_put(0x01c00000u, 0x280u);
    xcpu_cache_flush();
    VSCRATCH[3] = 5u;

    VSCRATCH[7] = v[0];         /* read back: expect lui t2,hi */

    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after;
    VSCRATCH[3] = 6u;

    vec_trigger();
    VSCRATCH[3] = 7u;

    cp0_write(12, 0x0000ff01u);

    for (i = 0; i < 4u; i++) v[i] = orig[i];
    xcpu_cache_flush();
    VSCRATCH[3] = 8u;

    vec_report();
    out_str("step: ");
    out_dec(VSCRATCH[3]);
    out_ch('\n');
    out_str("pp0: ");
    out_hex(VSCRATCH[4]);
    out_str(" ppnow: ");
    out_hex(VSCRATCH[5]);
    out_ch('\n');
    out_str("readback: ");
    out_hex(VSCRATCH[7]);
    out_ch('\n');
}

/* Determine where the exception window lives, using only windows already
 * known to be mapped.  Risky addresses (0xbfc*, physical 0) get their own
 * commands so a bus error costs only that one probe. */
static void cmd_vecprobe(void)
{
    int i;

    out_str("== safe vector reads ==\n");
    probe_word("0x80000180", 0x80000180u);
    probe_word("0x80000184", 0x80000184u);
    probe_word("0x80000080", 0x80000080u);
    probe_word("0x80000084", 0x80000084u);
    probe_word("0x80000000", 0x80000000u);
    probe_word("0x81e00180", 0x81e00180u);
    probe_word("0x81e00184", 0x81e00184u);
    probe_word("0x81e00000", 0x81e00000u);
    probe_word("0x81e00010", 0x81e00010u);
    probe_word("0x02000180", 0x02000180u);
    probe_word("0x02000184", 0x02000184u);
    probe_word("0x02000000", 0x02000000u);
    probe_word("0xa0000180", 0xa0000180u);
    probe_word("0xa1e00180", 0xa1e00180u);
    probe_word("0xa1e00000", 0xa1e00000u);
    probe_word("0xa1c00180", 0xa1c00180u);
    probe_word("0xa1c000a0", 0xa1c000a0u);

    out_str("== SRAM vector region 0xa1c00100..0xa1c002c0 (read-only) ==\n");
    {
        u32 a;
        for (a = 0xa1c00100u; a < 0xa1c002c0u; a += 16u) {
            u32 j;
            out_str("  ");
            out_hex(a);
            out_str(":");
            for (j = 0; j < 4u; j++) {
                out_ch(' ');
                out_hex(*(volatile u32 *)(a + j * 4u));
            }
            out_ch('\n');
        }
    }

    out_str("== system block 0xa1a00000 ==\n");
    for (i = 0; i < 8; i++)
        probe_word("", 0xa1a00000u + (u32)i * 4u);
    probe_word("", 0xa1a01000u);
    probe_word("", 0xa1a01014u);

    out_str("== writability (KSEG1 PSRAM only) ==\n");
    probe_writable(0xa2000180u, 0x4d41504eu);
    probe_writable(0xa2500000u, 0x4d41504fu);

    out_str("== post-write reads ==\n");
    probe_word("0x80000180", 0x80000180u);
    probe_word("0x02000180", 0x02000180u);
    out_str("done\n");
}

/* Risky: boot vector window.  A reset here means 0xbfc* is unmapped. */
static void cmd_vecbfc(void)
{
    out_str("== 0xbfc window ==\n");
    probe_word("0xbfc00000", 0xbfc00000u);
    probe_word("0xbfc00010", 0xbfc00010u);
    probe_word("0xbfc00180", 0xbfc00180u);
    probe_word("0xbfc00184", 0xbfc00184u);
    out_str("done\n");
}

/* Risky: physical 0. */
static void cmd_vec000(void)
{
    out_str("== physical 0 ==\n");
    probe_word("0x00000000", 0x00000000u);
    probe_word("0x00000010", 0x00000010u);
    probe_word("0x00000180", 0x00000180u);
    out_str("done\n");
}

/* Prove SRAM 0x81c00280 is writable, but restore it before returning so the
 * monitor is never left with a live stub it did not expect. */
static void cmd_vec280w(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    u32 orig[4], i, st;

    st = cp0_status();
    cp0_write(12, st & ~1u);

    out_str("== SRAM 0xa1c00100..0xa1c002c0 ==\n");
    {
        u32 a;
        for (a = 0xa1c00100u; a < 0xa1c002c0u; a += 16u) {
            out_str("  ");
            out_hex(a);
            out_str(":");
            for (i = 0; i < 4u; i++) {
                out_ch(' ');
                out_hex(*(volatile u32 *)(a + i * 4u));
            }
            out_ch('\n');
        }
    }
    out_str("== writability ==\n");
    probe_writable(0xa1c00280u, 0x4d41504eu);
    probe_writable(0xa1c00300u, 0x4d415050u);

    for (i = 0; i < 4u; i++) orig[i] = v[i];
    out_str("orig 0xa1c00280:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(orig[i]); }
    out_ch('\n');

    xcpu_cache_flush();
    vec_put(0x01c00000u, 0x280u);
    xcpu_cache_flush();

    out_str("wrote 0xa1c00280:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');

    for (i = 0; i < 4u; i++) v[i] = orig[i];
    xcpu_cache_flush();

    out_str("restored 0xa1c00280:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');

    cp0_write(12, st);
    out_str("done\n");
}

/* The RTOS loader copies its _sxr_Irq_handler to exactly 0x81c00280 and
 * then sets Status BEV=0.  So the XCPU's BEV=0 general-exception vector is
 * 0x81c00280 (non-standard).  Install the trampoline there. */
static void cmd_vec280(void)
{
    volatile u32 *v = (volatile u32 *)0xa1c00280u;
    u32 i;

    out_str("before 0xa1c00280:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');

    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after;

    xcpu_cache_flush();
    vec_put(0x01c00000u, 0x280u);
    xcpu_cache_flush();

    out_str("after  0xa1c00280:");
    for (i = 0; i < 4u; i++) { out_ch(' '); out_hex(v[i]); }
    out_ch('\n');
    out_str("vec280 installed, taking syscall...\n");

    cp0_write(12, cp0_status() & ~1u);
    vec_trigger();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

static u32 vec_setup(void)
{
    u32 i, k;
    u32 haddr = (u32)vec_handler;
    static const u32 slots[] = {
        0x080u, 0x100u, 0x180u, 0x200u
    };
    u32 stub[VEC_STUB_WORDS];

    stub[0] = 0x3c0a0000u | ((haddr >> 16) & 0xffffu);  /* lui t2,hi */
    stub[1] = 0x354a0000u | (haddr & 0xffffu);          /* ori t2,t2,lo */
    stub[2] = 0x01400008u;                              /* jr t2 */
    stub[3] = 0u;

    xcpu_cache_flush();

    for (i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
        volatile u32 *s = (volatile u32 *)(0xa0000000u + slots[i]);
        for (k = 0; k < VEC_STUB_WORDS; k++)
            s[k] = stub[k];
    }

    xcpu_cache_flush();
    return 0u;
}

static void vec_report(void)
{
    out_str("handler magic: ");
    out_hex(VSCRATCH[2]);
    out_ch('\n');
    out_str("EPC:           ");
    out_hex(VSCRATCH[0]);
    out_ch('\n');
    out_str("Cause:         ");
    out_hex(VSCRATCH[1]);
    out_str(" (exc ");
    out_dec((VSCRATCH[1] >> 2) & 0x1fu);
    out_str(")\n");
}

static void cmd_vhmin(void)
{
    VSCRATCH[2] = 0u;
    out_str("vhmin...\n");
    vh_min();
    out_str("magic ");
    out_hex(VSCRATCH[2]);
    out_ch('\n');
}

static void cmd_vhcp0(void)
{
    VSCRATCH[0] = 0u;
    VSCRATCH[2] = 0u;
    out_str("vhcp0...\n");
    vh_cp0();
    out_str("epc ");
    out_hex(VSCRATCH[0]);
    out_str(" magic ");
    out_hex(VSCRATCH[2]);
    out_ch('\n');
}

static void cmd_vhjump(void)
{
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after_plain;
    out_str("vhjump...\n");
    vh_jump();
    out_str("magic ");
    out_hex(VSCRATCH[2]);
    out_ch('\n');
}

static void cmd_vhcause(void)
{
    VSCRATCH[1] = 0u;
    out_str("vhcause...\n");
    vh_cause();
    out_str("cause ");
    out_hex(VSCRATCH[1]);
    out_ch('\n');
}

static void cmd_vhfull(void)
{
    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after_plain;
    out_str("vhfull...\n");
    vh_full();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

static void cmd_vhkreg(void)
{
    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after_plain;
    out_str("vhkreg...\n");
    vh_kreg();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}


static void cmd_vhk0(void)
{
    out_str("vhk0...\n");
    vh_k0();
    out_str("survived k0 clobber\n");
}

static void cmd_vhk1(void)
{
    out_str("vhk1...\n");
    vh_k1();
    out_str("survived k1 clobber\n");
}

static void cmd_vecreport(void)
{
    VSCRATCH[0] = 0xa2501234u;
    VSCRATCH[1] = 0x00000020u;
    VSCRATCH[2] = 0xdeadbeefu;
    out_str("vecreport...\n");
    vec_report();
}

/* Run the handler in place (payload .text, uncached PSRAM), no vector
 * involved.  Isolates handler correctness from cache/vector routing. */
static void cmd_vechandler(void)
{
    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after_plain;

    out_str("calling handler in payload, cont=");
    out_hex(VSCRATCH[6]);
    out_str("...\n");
    ((void (*)(void))((u32)vec_handler))();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

/* Call the trampoline at 0x80000080 directly.  Proves the copied stub and
 * handler are visible/executable, independent of hardware vector routing. */
/* Install the trampolines only, so the PC side can read back every alias. */
static void cmd_vecinst(void)
{
    u32 bad = vec_setup();
    out_str("vector install: ");
    out_str(bad ? "MISMATCH\n" : "ok\n");
}

static void cmd_vecdirect(void)
{
    u32 bad;

    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after_plain;

    bad = vec_setup();
    out_str("vector copy: ");
    out_str(bad ? "MISMATCH\n" : "ok\n");
    out_str("calling 0x80000080 directly...\n");

    ((void (*)(void))0x80000080u)();
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

/* Install the vectors and take a deliberate SYSCALL.  The core uses the
 * MIPS-I model (the monitor's handler ends in `rfe`), so the general
 * exception vector is 0x80000080. */
static void cmd_vectest(void)
{
    u32 bad;

    VSCRATCH[0] = 0u;
    VSCRATCH[1] = 0u;
    VSCRATCH[2] = 0u;
    VSCRATCH[6] = (u32)vec_after;

    bad = vec_setup();
    out_str("vector copy: ");
    out_str(bad ? "MISMATCH\n" : "ok\n");
    out_str("calling syscall...\n");

    /* No interrupts during the trap test. */
    cp0_write(12, cp0_status() & ~1u);

    vec_trigger();

    /* Restore the status the ROM monitor left us with. */
    cp0_write(12, 0x0000ff01u);
    vec_report();
}

static void cmd_help(void)
{
    out_str("commands:\n");
    out_str("  help            this text\n");
    out_str("  ping            pong\n");
    out_str("  uname           system name\n");
    out_str("  dmesg           boot log\n");
    out_str("  free            memory map\n");
    out_str("  echo TEXT       print TEXT\n");
    out_str("  keys            raw keypad state\n");
    out_str("  cpuid           CP0 PRId/Config/Status\n");
    out_str("  cp0 N           read CP0 register N\n");
    out_str("  cp0w N V        write CP0 register N\n");
    out_str("  cp0s N S        read CP0 register N, select S\n");
    out_str("  cp0sw N S V     write CP0 N select S\n");
    out_str("  poke ADDR V     write one KSEG1 word\n");
    out_str("  kpeek ADDR [N]  read via KSEG0 (no alias)\n");
    out_str("  vectest         install vector, take SYSCALL\n");
    out_str("  vhmin/vhcp0/vhjump  handler bring-up probes\n");
    out_str("  vhcause/vhfull  handler probes: Cause read, full logic\n");
    out_str("  vhkreg          handler logic using k0/k1\n");
    out_str("  vhk0/vhk1       clobber k0 / k1 and return\n");
    out_str("  vecreport       exercise the report routine only\n");
    out_str("  vechandler      run handler from PSRAM (no vector)\n");
    out_str("  sramvec         read-only dump of SRAM 0x81c00100..0x81c002c0\n");
    out_str("  ppread          read-only dump of page-protect 0xa1a0c000\n");
    out_str("  ppoff           zero the page-spy enable mask\n");
    out_str("  ppclr6          clear region-6 watch, single-word vector write test\n");
    out_str("  vscratch        print VSCRATCH[0..7]\n");
    out_str("  stat            decoded Status/Cause/EPC\n");
    out_str("  vecbev0         force BEV=0, install at 0x81c00280, syscall\n");
    out_str("  vecwtest        disarm, write+readback+restore 0x81c00280\n");
    out_str("  vecw1           one-word vector write, IRQs off, no syscall\n");
    out_str("  veccall280      disarm, install, call 0x81c00280 directly\n");
    out_str("  vec280x         disarm page-spy, install at 0x81c00280, syscall\n");
    out_str("  syscall         real handler: syscall ABI round-trip\n");
    out_str("  swint           real handler: software-interrupt dispatch\n");
    out_str("  excvec          install/readback/uninstall, no exception\n");
    out_str("  excram          readback test of the exception-stack region\n");
    out_str("  vec280w         test writability of 0x81c00280, restore\n");
    out_str("  vec280          install at the RTOS SRAM vector 0x81c00280\n");
    out_str("  vecprobe        map the vector window and test writability\n");
    out_str("  vecgrid         try a grid of vector offsets in PSRAM\n");
    out_str("  vecsram         try vector slots in real intsram\n");
    out_str("  vec4c           try non-standard vector at 0x80004c00\n");
    out_str("  vecinst         install vector trampolines only\n");
    out_str("  vecdirect       call the installed vector directly\n");
    out_str("  setebase        try to move exception base to 0x80000000\n");
    out_str("  iflush          flush caches (XCPU magic opcodes)\n");
    out_str("  cachetest       test R3000 cache isolation\n");
    out_str("  iflash          invalidate I-cache (R3000)\n");
    out_str("  peek ADDR [N]   read N words (KSEG1)\n");
    out_str("  lcd TEXT        print TEXT on the phone\n");
    out_str("  clear           clear the phone screen\n");
    out_str("reads use the KSEG1 alias; a bad address\n");
    out_str("can reset the phone.  no flash writes.\n");
}

static void cmd_dmesg(void)
{
    out_str("[0.000] C27i remote console, MIPS-I LE\n");
    out_str("[0.000] no MMU, 8 MiB PSRAM\n");
    out_str("[0.000] image loaded at 0x02500000\n");
    out_str("[0.000] executing from KSEG1 0xa2500000\n");
    out_str("[0.000] framebuffer 128x160 RGB565\n");
    out_str("[0.000] console: LCD + keypad\n");
    out_str("[0.000] transport: USB monitor + PSRAM\n");
    out_str("[0.000] watchdog armed 0xa1a02000\n");
    out_str("[0.000] no flash touched\n");
}

static void cmd_free(void)
{
    out_str("0x02000000  8 MiB PSRAM\n");
    out_str("0x02500000  kernel / this payload\n");
    out_str("0x02680000  command buffer\n");
    out_str("0x02681000  output buffer\n");
    out_str("0x02683000  shared state\n");
    out_str("0x1c000000  SRAM (ROM monitor)\n");
    out_str("RAM only, no flash\n");
}

static void cmd_peek(const char *p)
{
    u32 addr = parse_hex(&p);
    u32 n = parse_dec(&p);
    u32 i;
    volatile u32 *ptr;

    if (n == 0u)
        n = 1u;
    if (n > 16u)
        n = 16u;
    ptr = (volatile u32 *)kseg1(addr);
    for (i = 0; i < n; i++) {
        out_hex(addr + i * 4u);
        out_str(" = ");
        out_hex(ptr[i]);
        out_ch('\n');
    }
}

/* Read through KSEG0 exactly as given (no aliasing).  This is how exception
 * vectors and board code are fetched, and it may differ from KSEG1 if a boot
 * remap register is active. */
static void cmd_kpeek(const char *p)
{
    u32 addr = parse_hex(&p);
    u32 n = parse_dec(&p);
    u32 i;
    volatile u32 *ptr;

    if (n == 0u)
        n = 1u;
    if (n > 8u)
        n = 8u;
    ptr = (volatile u32 *)addr;
    for (i = 0; i < n; i++) {
        out_hex(addr + i * 4u);
        out_str(" = ");
        out_hex(ptr[i]);
        out_ch('\n');
    }
}

static void lcd_begin(void)
{
    u32 row;

    fbcon_set_colors(0xffff, 0x0000);
    if (STATE[0] != LCD_MAGIC) {
        fbcon_clear();
        STATE[0] = LCD_MAGIC;
        STATE[1] = 0;
    }
    row = STATE[1];
    if (row > 18u) {
        fbcon_clear();
        row = 0;
    }
    fbcon_set_pos(0, (int)row);
}

static void lcd_show(u32 cmdlen)
{
    u32 i, n;

    fbcon_puts("> ");
    for (i = 0; i < cmdlen && i < 30u; i++)
        fbcon_putc(CMD[i]);
    fbcon_putc('\n');

    n = opos;
    if (n > LCD_MAX)
        n = LCD_MAX;
    for (i = 0; i < n; i++)
        fbcon_putc(OUT[i]);
    if (opos > LCD_MAX)
        fbcon_puts("...\n");
    STATE[1] = (u32)fbcon_row();
}

u32 remote_run(void)
{
    const char *p;
    const char *tok;
    u32 len, toklen, status = 0;
    int is_clear = 0;

    /* First run after reset: ignore whatever was in PSRAM. */
    if (STATE[0] != LCD_MAGIC)
        STATE[2] = 0;
    STATE[2] = STATE[2] + 1u;

    /* Command length, capped to the buffer. */
    len = 0;
    while (len < 511u && CMD[len])
        len++;

    opos = 0;
    OUT[0] = 0;

    p = skip_ws((const char *)CMD);
    tok = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    toklen = (u32)(p - tok);

    if (toklen == 0u) {
        out_str("empty command\n");
        status = 1;
    } else if (tok_is(tok, toklen, "help")) {
        cmd_help();
    } else if (tok_is(tok, toklen, "ping")) {
        out_str("pong\n");
    } else if (tok_is(tok, toklen, "uname")) {
        out_str("C27i minikernel (bare metal, RAM only)\n");
        out_str("MIPS-I, no MMU, not Linux\n");
    } else if (tok_is(tok, toklen, "dmesg")) {
        cmd_dmesg();
    } else if (tok_is(tok, toklen, "free") ||
               tok_is(tok, toklen, "mem")) {
        cmd_free();
    } else if (tok_is(tok, toklen, "echo")) {
        out_str(skip_ws(p));
        out_ch('\n');
    } else if (tok_is(tok, toklen, "keys")) {
        out_str("K0=");
        out_hex(KPD0);
        out_str(" K1=");
        out_hex(KPD1);
        out_ch('\n');
    } else if (tok_is(tok, toklen, "cpuid")) {
        out_str("PRId   ");
        out_hex(cp0_prid());
        out_ch('\n');
        out_str("Config ");
        out_hex(cp0_config());
        out_ch('\n');
        out_str("Status ");
        out_hex(cp0_status());
        out_ch('\n');
    } else if (tok_is(tok, toklen, "cp0")) {
        u32 n = parse_dec(&p);
        out_str("cp0[");
        out_dec(n);
        out_str("] = ");
        out_hex(cp0_read(n));
        out_ch('\n');
    } else if (tok_is(tok, toklen, "iflush")) {
        cmd_iflush();
    } else if (tok_is(tok, toklen, "setebase")) {
        cmd_setebase();
    } else if (tok_is(tok, toklen, "cachetest")) {
        cmd_cachetest();
    } else if (tok_is(tok, toklen, "iflash")) {
        cmd_iflash();
    } else if (tok_is(tok, toklen, "vhcause")) {
        cmd_vhcause();
    } else if (tok_is(tok, toklen, "vhfull")) {
        cmd_vhfull();
    } else if (tok_is(tok, toklen, "vhkreg")) {
        cmd_vhkreg();
    } else if (tok_is(tok, toklen, "vhk0")) {
        cmd_vhk0();
    } else if (tok_is(tok, toklen, "vhk1")) {
        cmd_vhk1();
    } else if (tok_is(tok, toklen, "vecreport")) {
        cmd_vecreport();
    } else if (tok_is(tok, toklen, "vhmin")) {
        cmd_vhmin();
    } else if (tok_is(tok, toklen, "vhcp0")) {
        cmd_vhcp0();
    } else if (tok_is(tok, toklen, "vhjump")) {
        cmd_vhjump();
    } else if (tok_is(tok, toklen, "vechandler")) {
        cmd_vechandler();
    } else if (tok_is(tok, toklen, "vecbfc")) {
        cmd_vecbfc();
    } else if (tok_is(tok, toklen, "vec000")) {
        cmd_vec000();
    } else if (tok_is(tok, toklen, "sramvec")) {
        cmd_sramvec();
    } else if (tok_is(tok, toklen, "ppread")) {
        cmd_ppread();
    } else if (tok_is(tok, toklen, "ppoff")) {
        cmd_ppoff();
    } else if (tok_is(tok, toklen, "ppclr6")) {
        cmd_ppclr6();
    } else if (tok_is(tok, toklen, "vscratch")) {
        cmd_vscratch();
    } else if (tok_is(tok, toklen, "stat")) {
        cmd_stat();
    } else if (tok_is(tok, toklen, "vecwtest")) {
        cmd_vecwtest();
    } else if (tok_is(tok, toklen, "vecw1")) {
        cmd_vecw1();
    } else if (tok_is(tok, toklen, "veccall280")) {
        cmd_veccall280();
    } else if (tok_is(tok, toklen, "vecbev0")) {
        cmd_vecbev0();
    } else if (tok_is(tok, toklen, "vec280x")) {
        cmd_vec280x();
    } else if (tok_is(tok, toklen, "syscall")) {
        cmd_syscall();
    } else if (tok_is(tok, toklen, "syscall2")) {
        cmd_syscall2();
    } else if (tok_is(tok, toklen, "two")) {
        cmd_two();
    } else if (tok_is(tok, toklen, "excvec")) {
        cmd_excvec();
    } else if (tok_is(tok, toklen, "excram")) {
        cmd_excram();
    } else if (tok_is(tok, toklen, "swint")) {
        cmd_swint();
    } else if (tok_is(tok, toklen, "timer")) {
        cmd_timer();
    } else if (tok_is(tok, toklen, "ic")) {
        cmd_ic();
    } else if (tok_is(tok, toklen, "tick")) {
        cmd_tick();
    } else if (tok_is(tok, toklen, "tick2")) {
        cmd_tick2();
    } else if (tok_is(tok, toklen, "irqtest")) {
        cmd_irqtest();
    } else if (tok_is(tok, toklen, "tick3")) {
        cmd_tick3();
    } else if (tok_is(tok, toklen, "tick10")) {
        cmd_tick10();
    } else if (tok_is(tok, toklen, "tick100")) {
        cmd_tick100();
    } else if (tok_is(tok, toklen, "tickp")) {
        u32 per = parse_hex(&p);
        cmd_tickp(per, parse_dec(&p));
    } else if (tok_is(tok, toklen, "tickq")) {
        u32 per = parse_hex(&p);
        cmd_tickq(per, parse_dec(&p));
    } else if (tok_is(tok, toklen, "tickb")) {
        u32 per = parse_hex(&p);
        cmd_tickb(per, parse_dec(&p));
    } else if (tok_is(tok, toklen, "uptime")) {
        cmd_uptime();
    } else if (tok_is(tok, toklen, "sleepms")) {
        cmd_sleepms(parse_dec(&p));
    } else if (tok_is(tok, toklen, "tickisr")) {
        u32 per = parse_hex(&p);
        cmd_tickisr(per, parse_dec(&p));
    } else if (tok_is(tok, toklen, "tickm")) {
        u32 ctrl = parse_hex(&p);
        u32 per = parse_hex(&p);
        cmd_tickm(ctrl, per, parse_dec(&p));
    } else if (tok_is(tok, toklen, "clkdemo")) {
        cmd_clkdemo(parse_dec(&p));
    } else if (tok_is(tok, toklen, "tickscan")) {
        cmd_tickscan();
    } else if (tok_is(tok, toklen, "soak")) {
        cmd_soak(parse_dec(&p));
    } else if (tok_is(tok, toklen, "soakm")) {
        u32 m = parse_dec(&p);
        cmd_soakm(m, parse_dec(&p));
    } else if (tok_is(tok, toklen, "soakall")) {
        cmd_soakall(parse_dec(&p));
    } else if (tok_is(tok, toklen, "vec280w")) {
        cmd_vec280w();
    } else if (tok_is(tok, toklen, "vec280")) {
        cmd_vec280();
    } else if (tok_is(tok, toklen, "vecprobe")) {
        cmd_vecprobe();
    } else if (tok_is(tok, toklen, "vecgrid")) {
        cmd_vecgrid();
    } else if (tok_is(tok, toklen, "vecsram")) {
        cmd_vecsram();
    } else if (tok_is(tok, toklen, "vec4c")) {
        cmd_vec4c();
    } else if (tok_is(tok, toklen, "vecinst")) {
        cmd_vecinst();
    } else if (tok_is(tok, toklen, "vecdirect")) {
        cmd_vecdirect();
    } else if (tok_is(tok, toklen, "vectest")) {
        cmd_vectest();
    } else if (tok_is(tok, toklen, "poke")) {
        u32 addr = parse_hex(&p);
        u32 val = parse_hex(&p);
        volatile u32 *ptr = (volatile u32 *)kseg1(addr);
        ptr[0] = val;
        out_hex(addr);
        out_str(" <- ");
        out_hex(val);
        out_str(" readback ");
        out_hex(ptr[0]);
        out_ch('\n');
    } else if (tok_is(tok, toklen, "cp0w")) {
        u32 n = parse_dec(&p);
        u32 v = parse_hex(&p);
        out_str("write cp0[");
        out_dec(n);
        out_str("] = ");
        out_hex(v);
        out_str(" -> ");
        cp0_write(n, v);
        out_hex(cp0_read(n));
        out_ch('\n');
    } else if (tok_is(tok, toklen, "cp0s")) {
        u32 n = parse_dec(&p);
        u32 sel = parse_dec(&p);
        out_str("cp0[");
        out_dec(n);
        out_str("sel");
        out_dec(sel);
        out_str("] = ");
        out_hex(cp0_read_sel(n, sel));
        out_ch('\n');
    } else if (tok_is(tok, toklen, "cp0sw")) {
        u32 n = parse_dec(&p);
        u32 sel = parse_dec(&p);
        u32 v = parse_hex(&p);
        cp0_write_sel(n, sel, v);
        out_str("wrote cp0[");
        out_dec(n);
        out_str("sel");
        out_dec(sel);
        out_str("] = ");
        out_hex(v);
        out_str(" -> ");
        out_hex(cp0_read_sel(n, sel));
        out_ch('\n');
    } else if (tok_is(tok, toklen, "kpeek")) {
        cmd_kpeek(p);
    } else if (tok_is(tok, toklen, "peek")) {
        cmd_peek(p);
    } else if (tok_is(tok, toklen, "lcd")) {
        out_str("lcd: ");
        out_str(skip_ws(p));
        out_ch('\n');
    } else if (tok_is(tok, toklen, "clear")) {
        out_str("screen cleared\n");
        is_clear = 1;
    } else if (tok_is(tok, toklen, "wdt")) {
        wdt_kick();
        out_str("watchdog kicked\n");
    } else {
        u32 i;
        out_str("unknown command: ");
        for (i = 0; i < toklen && i < 32u; i++)
            out_ch(tok[i]);
        out_ch('\n');
        out_str("try help\n");
        status = 2;
    }

    OUT[opos] = 0;

    lcd_begin();
    if (is_clear) {
        fbcon_clear();
        STATE[1] = 0;
    } else {
        lcd_show(toklen);
        fbcon_putc('\n');
        STATE[1] = (u32)fbcon_row();
    }
    STATE[3] = status;

    wdt_kick();
    return 0x5a00f000u | (STATE[2] & 0xfffu);
}
