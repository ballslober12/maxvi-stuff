/* Interactive console for the MAXVI C27i (RDA8809).
 *
 * This is a small bare-metal shell, not Linux.  It runs entirely from RAM,
 * draws on the 128x160 framebuffer console, and reads the raw keypad scan
 * registers (0xa1a05000 / +4).
 *
 * The keypad has no letters printed on it, so text entry uses multi-tap, the
 * way a numeric keypad normally does:
 *
 *   2 abc   3 def   4 ghi   5 jkl   6 mno   7 pqrs   8 tuv   9 wxyz
 *   1 . , ? ! - / _ ; :      0 space
 *
 *   tap the same digit again (quickly) to cycle within its group
 *   wait ~1 s and the pending letter is committed
 *   '*' is backspace
 *   OK submits the line (there is no '#' mapping yet)
 */

#include "platform.h"

typedef unsigned int u32;

#define KPD0 (*(volatile u32 *)0xa1a05000u)
#define KPD1 (*(volatile u32 *)0xa1a05004u)

void fbcon_clear(void);
void fbcon_puts(const char *s);
void fbcon_putc(char c);
void fbcon_set_colors(unsigned short fg, unsigned short bg);
void fbcon_set_pos(int col, int row);
void fbcon_puts_at(int col, int row, const char *s, int width);
void fbcon_hex8(u32 v);
void fbcon_dec(u32 v);
int  fbcon_row(void);

#define COLS 16

/* ---- key map (from the guided hardware capture) ----------------------- */
struct keyent {
    u32 k0;
    u32 k1;
    char ch;
};

static const struct keyent keymap[] = {
    { 0x04000000u, 0x00000000u, '0' },
    { 0x00000010u, 0x00000000u, '1' },
    { 0x00001000u, 0x00000000u, '2' },
    { 0x00100000u, 0x00000000u, '3' },
    { 0x00000000u, 0x00000004u, '4' },
    { 0x00000400u, 0x00000000u, '5' },
    { 0x00040000u, 0x00000000u, '6' },
    { 0x00000000u, 0x00000002u, '7' },
    { 0x02000000u, 0x00000000u, '8' },
    { 0x08000000u, 0x00000000u, '9' },
    { 0x00000000u, 0x00000001u, '*' },
    { 0x01000000u, 0x00000000u, 'O' },
};

#define NKEYS (sizeof(keymap) / sizeof(keymap[0]))

static char lookup_key(u32 k0, u32 k1)
{
    u32 i;

    if (k0 == 0 && k1 == 0)
        return 0;
    for (i = 0; i < NKEYS; i++) {
        if (keymap[i].k0 == k0 && keymap[i].k1 == k1)
            return keymap[i].ch;
    }
    return '?';
}

static void spin(unsigned int n)
{
    volatile unsigned int i;
    for (i = 0; i < n; i++) {
        if ((i & 0x1ffu) == 0)
            wdt_kick();
    }
}

/* Non-blocking: return a key character on a fresh press, 0 if the keypad has
 * not changed since the last call (including a release). */
static u32 last0, last1;

static char key_poll(void)
{
    u32 k0 = KPD0;
    u32 k1 = KPD1;
    u32 s0, s1;
    int i;

    if (k0 == last0 && k1 == last1)
        return 0;

    /* Debounce: require the new state to hold for a few samples. */
    for (i = 0; i < 10; i++) {
        wdt_kick();
        s0 = KPD0;
        s1 = KPD1;
        if (s0 == k0 && s1 == k1)
            break;
        k0 = s0;
        k1 = s1;
    }
    last0 = k0;
    last1 = k1;
    if (k0 == 0 && k1 == 0)
        return 0;               /* release */
    return lookup_key(k0, k1);
}

/* ---- string helpers ---------------------------------------------------- */
static int streq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b)
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int strneq(const char *a, const char *b, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        if (a[i] != b[i])
            return 0;
        if (a[i] == 0)
            return 1;
    }
    return 1;
}

/* ---- line editor ------------------------------------------------------- */
#define LINE_MAX 21             /* prompt + text never needs more than 2 rows */
#define TAP_TIMEOUT 120         /* ~0.8 s of idle polling */

static char line[LINE_MAX + 1];
static int  line_len;
static int  last_digit;
static int  tap_index;
static int  tapping;
static int  in_row;             /* screen row where the prompt started */
static const char *in_prompt = "c27# ";
static int  in_plen = 5;

static const char *digit_group(char d)
{
    switch (d) {
    case '0': return " 0";
    case '1': return ".,?!-/_;:";
    case '2': return "abc2";
    case '3': return "def3";
    case '4': return "ghi4";
    case '5': return "jkl5";
    case '6': return "mno6";
    case '7': return "pqrs7";
    case '8': return "tuv8";
    case '9': return "wxyz9";
    }
    return "";
}

static int group_len(const char *g)
{
    int n = 0;
    while (g[n])
        n++;
    return n;
}

/* Repaint the input area (prompt + text) in place.  The input is always the
 * last thing on screen, so erasing a couple of rows below it is safe. */
static void input_redraw(void)
{
    int total = in_plen + line_len;
    int rows = total / COLS + 1;
    int r, i;

    if (rows > 2)
        rows = 2;
    for (r = 0; r < rows; r++) {
        fbcon_set_pos(0, in_row + r);
        for (i = 0; i < COLS; i++)
            fbcon_putc(' ');
    }
    fbcon_set_pos(0, in_row);
    fbcon_puts(in_prompt);
    for (i = 0; i < line_len; i++)
        fbcon_putc(line[i]);
    fbcon_set_pos(total % COLS, in_row + total / COLS);
    fbcon_putc('_');
}

static void commit_pending(void)
{
    tapping = 0;
    last_digit = 0;
    tap_index = 0;
}

static void line_append(char c)
{
    if (line_len >= LINE_MAX)
        return;
    line[line_len++] = c;
    line[line_len] = 0;
}

/* Read one complete line (OK submits).  Returns its length. */
static int read_line(const char *prompt)
{
    int idle = 0;
    char c;

    in_prompt = prompt;
    in_plen = 0;
    while (prompt[in_plen])
        in_plen++;

    line_len = 0;
    line[0] = 0;
    tapping = 0;
    last_digit = 0;
    tap_index = 0;

    /* The input area needs up to two rows.  If the output cursor is too close
     * to the bottom, start a clean screen rather than let the input scroll
     * away while it is being edited. */
    if (fbcon_row() > 17) {
        fbcon_clear();
        fbcon_puts("C27i shell (RAM only)\n");
    }
    in_row = fbcon_row();
    input_redraw();

    for (;;) {
        c = key_poll();

        if (c == 0) {
            if (tapping && ++idle > TAP_TIMEOUT) {
                commit_pending();
                input_redraw();
            }
            spin(2000);
            continue;
        }

        idle = 0;

        if (c >= '0' && c <= '9') {
            const char *g = digit_group(c);
            int n = group_len(g);

            if (tapping && last_digit == (int)c) {
                /* cycle inside this group, replacing the pending letter */
                tap_index++;
                if (tap_index >= n)
                    tap_index = 0;
                line[line_len - 1] = g[tap_index];
            } else {
                commit_pending();
                tapping = 1;
                last_digit = (int)c;
                tap_index = 0;
                line_append(g[0]);
            }
            input_redraw();
            continue;
        }

        if (c == '*') {
            commit_pending();
            if (line_len > 0) {
                line_len--;
                line[line_len] = 0;
            }
            input_redraw();
            continue;
        }

        if (c == 'O') {
            commit_pending();
            break;
        }

        /* unknown key: ignore */
    }

    input_redraw();
    fbcon_putc('\n');
    return line_len;
}

/* ---- commands ---------------------------------------------------------- */
/* Free-running 32.768 kHz clocksource (TIM+0x14).  Reading this register is
 * safe and does not disturb the interrupt/timer control block. */
#define TIM_UP (*(volatile u32 *)0xa1a02014u)

/* Interrupt-driven 100 Hz clockevent, implemented in remote.c.  Starting it
 * here means jiffies keep advancing while the shell is blocked waiting for
 * a keypress (the line editor just polls the keypad). */
extern void clk_start(u32 period);
extern void clk_stop(void);
extern u32 clk_get_jiffies(void);
extern volatile u32 clk_up0;

static u32 clk_ms(u32 t)
{
    return (t / 32768u) * 1000u + ((t % 32768u) * 1000u) / 32768u;
}

static u32 parse_u32(const char *s)
{
    u32 v = 0;
    int any = 0;

    while (*s == ' ')
        s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (u32)(*s - '0');
        s++;
        any = 1;
    }
    return any ? v : 0u;
}

static void cmd_uptime(void)
{
    u32 t = TIM_UP;
    u32 j = clk_get_jiffies();
    u32 d = t - clk_up0;

    fbcon_puts("uptime ");
    fbcon_dec(t / 32768u);
    fbcon_puts("s ");
    fbcon_dec(clk_ms(t));
    fbcon_puts("ms ticks=");
    fbcon_hex8(t);
    fbcon_putc('\n');
    fbcon_puts("jiffies=");
    fbcon_dec(j);
    if (d && j < 131000u) {          /* j*32768 must not overflow */
        fbcon_puts(" hz=");
        fbcon_dec((j * 32768u) / d);
    }
    fbcon_putc('\n');
}

static void cmd_sleep(u32 ms)
{
    u32 start = clk_get_jiffies();
    u32 want = ms / 10u;             /* 10 ms per jiffy at 100 Hz */
    u32 up0 = TIM_UP;
    u32 budget = ms * 4u + 1000u;

    if (want == 0u)
        want = 1u;
    while ((u32)(clk_get_jiffies() - start) < want) {
        wdt_kick();
        if (clk_ms((u32)(TIM_UP - up0)) > budget)
            break;                   /* tick stalled: never hang */
    }
    fbcon_puts("slept ");
    fbcon_dec(ms);
    fbcon_puts(" ms j=");
    fbcon_dec((u32)(clk_get_jiffies() - start));
    fbcon_putc('\n');
}

static void cmd_dmesg(void)
{
    fbcon_puts("[0.000] C27i minikernel, MIPS-I LE\n");
    fbcon_puts("[0.000] no MMU, 8 MiB PSRAM\n");
    fbcon_puts("[0.000] loaded at 0x02500000\n");
    fbcon_puts("[0.000] running from KSEG1 RAM\n");
    fbcon_puts("[0.000] framebuffer 128x160\n");
    fbcon_puts("[0.000] console: LCD + keypad\n");
    fbcon_puts("[0.000] watchdog armed (0xa1a02000)\n");
    fbcon_puts("[0.000] keypad scan ok\n");
    fbcon_puts("[0.000] no flash touched\n");
}

static void cmd_free(void)
{
    fbcon_puts("0x02000000 8M PSRAM\n");
    fbcon_puts("0x02500000 kernel/this image\n");
    fbcon_puts("0x02700000 key buffer\n");
    fbcon_puts("0x1c000000 SRAM (monitor)\n");
    fbcon_puts("RAM only, no flash\n");
}

static void cmd_help(void)
{
    fbcon_puts("shortcuts (key then OK):\n");
    fbcon_puts("1 help   2 dmesg\n");
    fbcon_puts("3 free   4 uname\n");
    fbcon_puts("5 kpd    6 clear\n");
    fbcon_puts("7 exit   8 uptime\n");
    fbcon_puts("9 jiffies\n");
    fbcon_puts("words: dmesg free kpd\n");
    fbcon_puts("       uname help clear\n");
    fbcon_puts("       uptime jiffies\n");
    fbcon_puts("       sleep N\n");
    fbcon_puts("* backspace, wait 1s\n");
    fbcon_puts("to commit a letter\n");
}

static void cmd_kpd(void)
{
    int i;
    char c;

    fbcon_puts("key monitor; OK quits\n");
    last0 = 0xffffffffu;
    last1 = 0xffffffffu;
    for (i = 0; i < 20000; i++) {
        c = key_poll();
        if (c) {
            fbcon_puts("key ");
            if (c == '*' || c == 'O')
                fbcon_putc(c);
            else
                fbcon_putc(c);
            fbcon_puts(" K0=");
            fbcon_hex8(last0);
            fbcon_puts(" K1=");
            fbcon_hex8(last1);
            fbcon_putc('\n');
            if (c == 'O')
                return;
        }
        spin(2000);
    }
    fbcon_puts("timeout\n");
}

/* Returns 0 to stay in the shell, 1 to exit. */
static int run_command(void)
{
    line[line_len] = 0;

    if (line_len == 0)
        return 0;

    /* single-key shortcuts */
    if (line_len == 1) {
        switch (line[0]) {
        case '1': cmd_help();  return 0;
        case '2': cmd_dmesg(); return 0;
        case '3': cmd_free();  return 0;
        case '4': fbcon_puts("C27i minikernel (RAM only)\n"); return 0;
        case '5': cmd_kpd();   return 0;
        case '6': fbcon_clear(); return 0;
        case '7': return 1;
        case '8': cmd_uptime(); return 0;
        case '9': cmd_uptime(); return 0;
        }
    }

    if (streq(line, "help"))
        cmd_help();
    else if (streq(line, "dmesg"))
        cmd_dmesg();
    else if (streq(line, "free"))
        cmd_free();
    else if (streq(line, "uname"))
        fbcon_puts("C27i minikernel (RAM only)\n");
    else if (streq(line, "clear"))
        fbcon_clear();
    else if (streq(line, "kpd"))
        cmd_kpd();
    else if (streq(line, "uptime"))
        cmd_uptime();
    else if (streq(line, "jiffies"))
        cmd_uptime();
    else if (strneq(line, "sleep ", 6))
        cmd_sleep(parse_u32(&line[6]));
    else if (streq(line, "exit") || streq(line, "reboot"))
        return 1;
    else if (strneq(line, "echo ", 5))
        fbcon_puts(&line[5]);
    else {
        fbcon_puts("unknown: ");
        fbcon_puts(line);
        fbcon_putc('\n');
        fbcon_puts("try help\n");
    }
    return 0;
}

u32 shell_run(void)
{
    int i;

    fbcon_set_colors(0xffff, 0x0000);
    fbcon_clear();
    fbcon_puts("C27i minikernel\n");
    fbcon_puts("bare metal, RAM only\n");
    fbcon_puts("not Linux (no MMU)\n");
    fbcon_putc('\n');

    /* Login accepts any name, then drops to the shell. */
    read_line("login: ");

    /* Interrupt-driven 100 Hz clockevent.  Started after login so the first
     * keypad use happens on the plain polling path; jiffies then advance even
     * while the line editor is blocked polling the keypad. */
    clk_start(0x147u);
    fbcon_puts("welcome\n");
    fbcon_puts("type help\n");

    for (;;) {
        wdt_kick();
        read_line("c27# ");
        if (run_command())
            break;
    }

    clk_stop();
    fbcon_puts("logout, returning to the ROM monitor\n");
    for (i = 0; i < 20; i++)
        wdt_kick();
    return 0x5a000e00u;
}
