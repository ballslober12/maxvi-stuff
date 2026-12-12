/* Tiny 8x8 framebuffer console for the C27i's 128x160 RGB565 panel.
 * 16 columns x 20 rows, scrolling.  No libc.
 */

#include "font8x8.h"
#include "platform.h"

typedef unsigned short u16;
typedef unsigned int   u32;

#define FB    ((volatile u16 *)0xa23ff000u)   /* KSEG1 of 0x023ff000 */
#define W     128
#define H     160
#define COLS  (W / 8)
#define ROWS  (H / 8)

static int cx, cy;
static u16 fg_col = 0xffff;
static u16 bg_col = 0x0000;



void fbcon_set_colors(u16 fg, u16 bg)
{
    fg_col = fg;
    bg_col = bg;
}

void fbcon_clear(void)
{
    u32 i;
    for (i = 0; i < (u32)W * H; i++) {
        FB[i] = bg_col;
        wdt_kick();
    }
    cx = 0;
    cy = 0;
}

void fbcon_set_pos(int col, int row)
{
    /* volatile keeps the compiler from emitting MOVN/MOVZ (not implemented by
     * this core) for these clamps. */
    volatile int c = col;
    volatile int r = row;

    if (c < 0) c = 0;
    if (c > COLS) c = COLS;
    if (r < 0) r = 0;
    if (r > ROWS) r = ROWS;
    cx = c;
    cy = r;
}

int fbcon_row(void)
{
    return cy;
}

static void glyph(int x, int y, unsigned char ch)
{
    const unsigned char *g;
    int r, c;

    if (ch < 32 || ch > 126)
        ch = '?';
    g = font8x8[ch - 32];
    for (r = 0; r < 8; r++) {
        unsigned char bits = g[r];
        volatile u16 *p = FB + (y + r) * W + x;
        for (c = 0; c < 8; c++) {
            /* Bitwise select: this core has no MOVN/MOVZ, so never let the
             * compiler turn the ternary into a conditional move. */
            u32 bit  = (bits >> (7 - c)) & 1u;
            u32 mask = 0u - bit;            /* 0xffffffff or 0 */
            p[c] = (u16)(((u32)fg_col & mask) |
                         ((u32)bg_col & ~mask));
        }
        wdt_kick();
    }
}

static void scroll(void)
{
    u32 i;
    const u32 row = (u32)W * 8;
    const u32 total = (u32)W * H;

    for (i = 0; i + row < total; i++) {
        FB[i] = FB[i + row];
        wdt_kick();
    }
    for (; i < total; i++)
        FB[i] = bg_col;
    wdt_kick();
}

void fbcon_putc(char ch)
{
    if (ch == '\n') {
        cx = 0;
        cy++;
    } else if (ch == '\r') {
        cx = 0;
    } else if (ch == '\t') {
        cx = (cx + 4) & ~3;
        if (cx >= COLS) {
            cx = 0;
            cy++;
        }
    } else if (ch == '\b') {
        if (cx > 0) {
            cx--;
            glyph(cx * 8, cy * 8, ' ');
        }
    } else {
        wdt_kick();
        glyph(cx * 8, cy * 8, (unsigned char)ch);
        cx++;
        if (cx >= COLS) {
            cx = 0;
            cy++;
        }
    }
    while (cy >= ROWS) {
        scroll();
        cy--;
    }
}

void fbcon_puts(const char *s)
{
    while (*s)
        fbcon_putc(*s++);
}

/* print a string at a fixed cell position, padded to `width` cells */
void fbcon_puts_at(int col, int row, const char *s, int width)
{
    int n = 0;
    fbcon_set_pos(col, row);
    while (*s) {
        fbcon_putc(*s++);
        n++;
    }
    while (n++ < width)
        fbcon_putc(' ');
}

/* 8 hex digits */
void fbcon_hex8(u32 v)
{
    int i;
    for (i = 28; i >= 0; i -= 4) {
        int d = (v >> i) & 0xf;
        fbcon_putc(d < 10 ? '0' + d : 'a' + d - 10);
    }
}

/* decimal */
void fbcon_dec(u32 v)
{
    char buf[12];
    int i = 0;
    if (v == 0) {
        fbcon_putc('0');
        return;
    }
    while (v && i < (int)sizeof(buf)) {
        buf[i++] = '0' + (v % 10);
        v /= 10;
    }
    while (i--)
        fbcon_putc(buf[i]);
}
