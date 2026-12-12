#ifndef PLATFORM_H
#define PLATFORM_H

/* Hardware watchdog for the RDA8809.
 *
 * The block lives at 0xa1a02000 (KSEG1) - NOT 0x1a00020, which is a different
 * peripheral.  Verified against the Coolsand SDK:
 *
 *   hal_TimWatchDogKeepAlive(): if (ctrl & 8) ctrl = 0x00010000;
 *   hal_TimWatchDogOpen():      load = (period << 1) & 0xffffff;
 *                               ctrl = (ctrl & 8) ? 0x00010000 : 1;
 *   hal_TimWatchDogClose():     ctrl = 0x10; load = 0;
 *
 * So: bit 3 = running, bit 16 = kick/reload, 1 = start, 0x10 = stop.
 * Never write the stop bit once the payload is live.
 */
#define WDT_BASE   0xa1a02000u
#define WDT_CTRL   (WDT_BASE + 0x08u)
#define WDT_LOAD   (WDT_BASE + 0x0cu)
#define WDT_KICK   0x00010000u
#define WDT_START  0x00000001u
#define WDT_STOP   0x00000010u

/* Keep this inline: it is called from inside pixel loops. */
static inline void wdt_kick(void)
{
    *(volatile unsigned int *)WDT_CTRL = WDT_KICK;
}

static inline void wdt_start_max(void)
{
    /* 24-bit load field; 0xfffffe is the largest even value that fits. */
    *(volatile unsigned int *)WDT_LOAD = 0x00fffffeu;
    *(volatile unsigned int *)WDT_CTRL = WDT_START;
}

#endif
