# RDA8809 / MAXVI C27i register map (recovered)

All addresses are physical. Add `0x80000000` for KSEG0 or `0xa0000000` for
KSEG1 (uncached). The boot ROM is also visible at KSEG0 `0x81e00000`.

## Memory

| Range | Size | Use |
|---|---|---|
| `0x01c00000..0x01c10000` | 64 KiB | on-chip SRAM; ROM monitor state lives here |
| `0x01e00000..0x01e10000` | 64 KiB | mask boot ROM (`__xcpu_start`, USB/UART monitor) |
| `0x02000000..0x02800000` | 8 MiB | PSRAM (confirmed by write/read at `0x027ff000`) |
| `0x08000000..0x08400000` | 4 MiB | SPI flash (full dump available) |

Framebuffers inside PSRAM:

| Address | Use |
|---|---|
| `0x023ff000` | LCD layer 0 (visible), 128x160 RGB565, stride 256 B |
| `0x02409000` | LCD layer 1 (double buffer) |
| `0x02500000..0x027fffff` | 3 MiB | free PSRAM staging for payloads |

## ROM monitor / exec mailbox

- USB IDs: monitor `1e04:0900` / `1e04:0904`; mass storage `1e04:0920`;
  ROM USB gadget `0525:a4a7`.
- Mailbox in SRAM:
  - `0x01c000a0` = command (`0xff` = exec)
  - `0x01c000a4` = entry PC
  - `0x01c000a8` = stack pointer
  - `0x01c000ac` = argument in `$a0`
  - `0x01c000b0` = return value `$v0` written after the payload returns
- Exec stub `boot_HstMonitorX` at `0x81e002d0`:
  loads SP/entry/arg, invalidates D-cache, `jalr` entry, stores `$v0` to
  `0x01c000b0`. **It arms no timeout** — a payload that never returns simply
  never comes back. The resets seen on long payloads are the hardware watchdog.

## Exec addressing (critical)

The monitor's exec stub and the payloads do **not** agree on address spaces.
`boot_HstMonitorX` in the ROM runs from the ROM/PSRAM and jumps to whatever
entry word is written to `0x01c000a4`. Payloads that were loaded at
`0x02500000` (a KUSEG/unmapped address) could be *fetched* there, but a plain
data load from the same address (`lw $2, 0($8)`, `$8 = 0x02500000`) resets the
core. A one-instruction probe proved this: fetch at `0x02500000` returns
`0x5a000000`, while `lw` from `0x02500000` drops USB instantly.

Correct rule:

- **Load** the flat image at the monitor-visible physical address
  `0x02500000` (block writes verify correctly).
- **Link and execute** it at the KSEG1 uncached alias `0xa2500000`. KSEG1 is
  physical `0x02500000` with the cache bypassed; loads, stores and fetches all
  work there, and the framebuffer/stack have always worked at KSEG1
  (`0xa23ff000`, `0xa2600000`).
- Never run payload code at KUSEG (`0x0xxxxxxx`) if it touches data.

The kernel's `link.ld` therefore places everything at `0xa2500000`, and
`tools/runstage0.py` loads at `0x02500000` but enters at `0xa2500000`.

### Register contract with the exec stub

`boot_HstMonitorX` stores the monitor's stack pointer in **`$s0`** before it
switches `sp` to the payload stack, and reloads it with `move sp,s0` after the
payload returns. A payload that clobbers `$s0` therefore makes the monitor
resume on a garbage stack and reset the phone — the payload itself can look
completely successful. Keep `$s0` (and, to be safe, all `$s0..$s7`) intact.

`boot/start.S` is deliberately register-clean: it uses only `$t0..$t2`, `$v0`,
`$a0` and `$sp`, keeps no state in memory, and by default leaves `sp` on the
monitor's own stack. A private PSRAM stack (`0xa2600000`) is opt-in with an
argument bit until it is proven safe.

### Stale I-cache (secondary)

`boot_HstMonitorX` invalidates **only the D-cache** before jumping
(`.word 0xbc000002`); the I-cache is not invalidated. Executing a payload at
an address that previously held different code can therefore run stale
instructions. Running from KSEG1 makes this moot because KSEG1 is uncached.

The ROM exposes whole-cache invalidate primitives as single custom
instructions, if a cached (KSEG0) payload is ever needed:

| Symbol | Instruction | Effect |
|---|---|---|
| `boot_InvalidCache` (`0x81e00360`) | `0xbc000000` | invalidate all |
| `boot_InvalidICache` (`0x81e00378`) | `0xbc000001` | invalidate I-cache |
| `boot_InvalidDCache` (`0x81e00398`) | `0xbc000002` | invalidate D-cache |

`boot/tramp.S` (a 36-byte trampoline at `0x02580000` that issues
`0xbc000001` then jumps to the payload) was built while chasing this. It did
**not** fix the resets, because the fault was the KUSEG data access, not the
I-cache. It is kept only as a reference and is no longer used.

## Instruction set caveats

The core reports PRId `0x00000002` and, despite presenting as a MIPS32 SoC,
**implements only MIPS I** for the integer instruction stream. Two things it
does *not* have:

- `MOVN`/`MOVZ` (conditional move) — GCC emits these for ternaries,
  `min`/`max` and clamps.
- `MUL` (the MIPS32 three-operand multiply), plus the rest of SPECIAL2 /
  SPECIAL3 (`madd`, `clz`, `ext`, `ins`, `seb`, `seh`, `wsbh`, `rotr`).

Executing one raises a reserved-instruction exception, which the ROM turns
into a reset with no diagnostic. This is what made "clear screen works, draw
text resets": both `movn` and then `mul` appear only in the glyph loop.

Fix and rules:

- Build with **`-march=mips1`**. Multiplication then uses
  `mult`/`mflo` and division uses `div`/`mflo`, which the core does implement
  (the Coolsand keypad driver uses them).
- Avoid conditional-move idioms in C anyway: write bitwise selects
  (`mask = 0 - bit; v = (a & mask) | (b & ~mask)`) and keep clamps in
  `volatile` temporaries so they become branches.
- The `Makefile` `check` target disassembles the image and **fails the build**
  if any post-MIPS-I instruction is emitted.

## Watchdog (`0x01a02000` block)

The watchdog base literal in the SDK is **`0xa1a02000`** (KSEG1), i.e. physical
`0x01a02000`. Earlier notes used `0x01a00020`, which is a different peripheral:
kicking it does nothing and long payloads reset when the real WDT expires.

| Offset | Register | Notes |
|---|---|---|
| `+0x08` | WDT control | bit 0 start, bit 3 running, bit 4 stop, bit 16 kick |
| `+0x0c` | WDT load/period | `(period << 1) & 0x00ffffff` |

Verified code:

```c
/* hal_TimWatchDogKeepAlive */
if (*(u32 *)(0xa1a02008) & 8)
        *(u32 *)(0xa1a02008) = 0x00010000;

/* hal_TimWatchDogOpen */
*(u32 *)(0xa1a0200c) = (period << 1) & 0x00ffffff;
*(u32 *)(0xa1a02008) = (ctrl & 8) ? 0x00010000 : 1;

/* hal_TimWatchDogClose */
*(u32 *)(0xa1a02008) = 0x10;
*(u32 *)(0xa1a0200c) = 0;
```

So the safe bring-up does:

```c
*(u32 *)0xa1a0200c = 0x00fffffe;   /* maximum 24-bit period */
*(u32 *)0xa1a02008 = 1;            /* start */
*(u32 *)0xa1a02008 = 0x00010000;   /* kick */
```

and keeps kicking. Never write `0x10` once a payload is live.

SDK symbols: `hal_TimWatchDogKeepAlive=0x82008e58`, `Close=0x82008e74`,
`SetPeriod=0x82009080`, `Open=0x820090bc`. `WatchDog_*` at `0x88085850+`
just call these.

### Timer / tick (`0xa1a02000`, same window as the WDT)

Decoded from the shipped `SW_V2130_csdk.elf` and **verified on the phone**.

| Offset | Register | Semantics |
|---|---|---|
| `+0x00` | tick control | start: `(period & 0x00ffffff) \| 0x61000000`; write `0` stops |
| `+0x04` | tick value | `hal_TimTickGetVal` reads this |
| `+0x08` | WDT control | see WDT section |
| `+0x0c` | WDT load | see WDT section |
| `+0x14` | uptime | advances in the same domain as the tick period |
| `+0x18` | IRQ enable | `hal_TimTickIrqSetMask(1)` -> write 1 |
| `+0x1c` | IRQ disable | `hal_TimTickIrqSetMask(0)` -> write 1 |
| `+0x20` | IRQ clear | ISR writes `1` |
| `+0x24` | IRQ status | live `0x00010001` (bits 0 and 16) |

**The tick is a one-shot, not auto-reload.** The RTOS model is:

1. thread context calls `hal_TimTickStart(0x8000)`;
2. on expiry the ISR acks the timer (`+0x20 = 1`) and `hal_TickIrqHandler`
   **stops** it (`+0x00 = 0`);
3. the scheduler restarts it from *thread context*.

Re-arming `+0x00` after the timer ack **from inside the ISR is fine** once the
ISR stops writing `IC +0x0c`/`+0x14` (see below). The earlier "ISR re-arm
storms" result was caused by the controller clear/EOI writes, not by the
re-arm itself. Thread-context re-arm also works.

### Working 100 Hz clockevent (verified 2026-12-11)

Three rules make sustained ticks work **and** keep the ROM monitor alive:

1. The ISR must **not write the interrupt-controller clear/EOI registers**.
   The timer ack (`+0x20 = 1`) alone deasserts the level. Default policy
   (`irq_ic_mode == 2`): timer `+0x20 = 1`, no `IC +0x0c`, no `IC +0x14`.
2. Re-arm the one-shot after the ack. This works **inside the ISR** (the
   preferred kernel model — ticks continue even if the interrupted context
   blocks) as well as from thread context:
   `TIM+0x20 = 1; TIM+0x00 = 0x61000000 | period;`.
3. **Do not read the live timer/controller block before arming.** A
   diagnostic pre-snapshot that read `TIM+0x00..+0x24` / `IC+0x00..+0x2c`
   silently disarmed the next one-shot every time. Snapshots are now opt-in
   (`tick_snap`, default 0). Writing the block is fine; reading some of it
   first is not.

Measured on hardware (first payload of a fresh boot, then repeated in the
same boot):

```
tickp 0x147 100 ->
  ticks=100 irqs=100 period=0x00000147 to=0
  dt min=0x00000149 max=0x00000149 sum=0x00007f3b

tickp 0x147 1000 ->
  ticks=1000 irqs=1000 period=0x00000147 to=0
  dt min=0x00000149 max=0x00000149 sum=0x000503df
```

That is **100 Hz sustained for 10 s with zero jitter**; each interval is
`0x149` uptime ticks (~10.04 ms), i.e. the programmed `0x147` plus two ticks
of thread-context re-arm overhead. The uptime domain is ~32.768 kHz, so
`0x147` = 10 ms and the SDK's `0x8000` = 1 s.

A `tickscan` at every period from `0x8000` (1 s) down to `0x40` (~2 ms)
produced one interrupt each, so the one-shot itself handles short periods.

Higher sustained rates also work with thread re-arm after the read-poison fix:

```
tickp 0x51 400 ->
  ticks=400 irqs=400 period=0x00000051 to=0
  dt min=0x00000053 max=0x00000053 sum=0x0000815d
```

That is ~395 Hz for ~1 s with zero jitter (`0x53` ≈ 2.53 ms), monitor still
idle afterwards. A hard uptime budget (`3 * target * period + 0x8000`) remains
as a guard in case a bad period ever produces late ticks.

**No hardware auto-reload mode found.** `0x23000000 | period` (the monitor's
control word) is also one-shot: it fires once and then stops. `0x27000000 |
period` does not fire at all. Only `0x61000000 | period` is usable, and every
tick must be re-armed in software.

**ISR re-arm (the kernel model) is verified and preferred:**

```
tickisr 0x147 1000 ->
  ticks=1000 irqs=1000 to=0
  dt min=0x00000149 max=0x00000149 sum=0x000503df

tickisr 0x51 400 ->
  ticks=400 irqs=400 to=0
  dt min=0x00000053 max=0x00000053 sum=0x0000815d
```

100 Hz for 10 s and ~395 Hz for ~1 s, zero jitter, monitor idle afterwards.
The ISR writes `+0x20 = 1` (ack) then `+0x00 = 0x61000000 | period` (re-arm),
and never touches the controller clear/EOI registers.

### Free-running clocksource (`+0x14`)

`TIM+0x14` is a free-running 32.768 kHz counter, independent of the IRQ. It is
the other half of a kernel clock and needs no interrupt at all:

```
uptime -> ticks=0x0016a733 ms=45306 s=45
sleepms 1000 -> slept ticks=0x00008000 ms=1000   (exactly 32,768 ticks)
sleepms 2500 -> slept ticks=0x00014001 ms=2500
```

`TIM+0x14` wraps every ~36 h. Reading just this register is safe; it is the
control/status block before arming that must not be read. Commands `uptime`
and `sleepms <n>` use it and are safe to run repeatedly (they never reprogram
`+0x00` and therefore do not trigger the monitor's delayed death).

### Monitor survival (solved 2026-12-11)

The monitor's USB used to die a command or two after a timer payload because
cleanup disabled its own tick. On a fresh boot it keeps:

* `TIM+0x00 = 0x23000010`, timer IRQ mask set (`TIM+0x18` reads 1);
* controller source mask `IC+0x20 = 5` (bit0 TCU + bit2 FINT).

Cleanup now restores exactly that baseline **without reading it first**:
`TIM_CTL = orig`, `TIM_IRQEN = 1`, `IC+0x20 = 5`, and it no longer disables
the controller source. After this change the monitor survived a 13-entry
period scan, a 100-tick run, a 1000-tick run, and a 2.5 ms run in one boot.

It is still not perfect: after a timer payload the monitor can reset itself
(USB re-enumerates) a minute or two later. Batch development work promptly
after a power cycle. A real kernel owns the CPU and never returns, so this
only affects interactive debugging over the monitor.

## Interrupt controller (`0x01a01000`)

`hal_IrqDispatch` decoded correctly (MIPS16): it reads `+0x00`, saves `+0x08`,
then writes **`+0x0c = -1`** (clear *all* pending) and **`+0x14 = 1`** (EOI),
and dispatches each set status bit.

For our timer we do **not** mirror that: clearing all pending drops unrelated
sources, and on this ROM monitor it leaves USB dead. Acknowledging the timer
(`+0x20 = 1`) is sufficient to deassert the level and keeps the monitor alive.

| Offset | Register | Semantics |
|---|---|---|
| `+0x00` | status | per-source pending bitmap; timer = bit 10 (`0x400`) |
| `+0x04` | status / FINT | `hal_FintIrqGetStatus` = bit 2 |
| `+0x08` | mask copy | read; live `0xffff7fff` |
| `+0x0c` | clear pending | write `-1` clears all (write-1-to-clear) |
| `+0x14` | EOI | write `1` |
| `+0x18` | clock/power | low-power code writes `0x80`, `-1`, `0` |
| `+0x20` | source enable | write `4` (source 2 = TCU/timer) |
| `+0x24` | source disable | write `4` |
| `+0x28` | FINT source ack | `hal_FintIrqHandler(n)` -> `1<<n` |

`boot_IrqDispatch` reads `0x01a01000` and tests bit 26 (`0x04000000`) for USB;
any other taken interrupt self-loops (`j 0x1e0147c`) -> watchdog reset. Once
our vector at `0x81c00280` is installed, non-timer sources must be handled too.

**Safety:** a payload that writes `+0x0c`/`+0x14`/`+0x28` *outside* a real
interrupt handler wedges the monitor (observed repeatedly). For the timer,
avoid them entirely: `+0x20 = 1` is enough. If a payload ever must touch the
controller clear/EOI, do it only from inside an ISR with the vector installed.

## Exception entry (proven)

`syscall`, a software interrupt (`Cause.IP0`), and a real hardware timer
interrupt (`Cause.IP2`) all reach our handler at `0x81c00280` and return via
`jr $(return pc); rfe`. The handler must not clobber `k0/k1` before the ROM
saves them; the trampoline uses `$1`. See `minikernel/vectors.S`.

### Monitor survival

Solved by the baseline restore described under *Working 100 Hz clockevent*:
put back `TIM+0x00 = orig`, `TIM+0x18 = 1`, `IC+0x20 = 5`, leave the source
enabled, and never read the live block before arming. Multiple timer payloads
now run in one boot. If a too-fast period is requested, `do_tick` has a hard
uptime budget (`3 * target * period + 0x8000`) so it returns instead of
burning minutes while kicking the watchdog.

### Soak test status

`soakall` / ISR re-arm modes are superseded by the thread-context re-arm now
proven above. `tickp 0x147 1000` is the current long-run baseline. Next step is
to wrap this tick as a clockevent and drive a monotonic time base from it.

## UART (`0x01a15000`)

From `boot_UartMonitorSend` / `Get` (ROM):

| Offset | Register | Notes |
|---|---|---|
| `+0x04` | status / FIFO level | send waits for `value & 0x1f00 != 0`; get waits for `value & 0x3f != 0` |
| `+0x08` | data | write TX byte / read RX byte |

There is also `boot_UartMonitorOpen/Close` and `clkInitUART1/2` in the firmware,
so a UART is definitely present. Whether TX/RX are bonded out is a hardware
question (test pads / USB pins).

## LCD ("Gouda") `0x01a21000`

Layer descriptors, 0x14 bytes each, fields `+0x00 ctrl, +0x04 ?, +0x08 size,
+0x0c fmt, +0x10 addr`:

| Layer | Base | Live values |
|---|---|---|
| 0 | `0x01a61040` | ctrl `0x80000200`, size `0x009f007f`, fmt `0x0ff1001f`, addr `0x023ff0a4` |
| 1 | `0x01a61054` | addr `0x024090a4` |
| 2 | `0x01a61068` | unused by the app (writes are ignored) |

Low byte `0xa4` in the address register is flags; the frame base is
`addr & ~0xfff`. The app repaints layer 0 roughly every second, so writes to
`0x023ff000` are overwritten quickly.

## CP0 / CPU

- `__xcpu_start` at `0x81e00000` is MIPS32 and executes `mtc0` to Status
  (`0x40886000` at `0x81e0015c`), so CP0 exists.
- `Config` read back `0x00000000` -> MMU type 0 (no TLB). `PRId` read `0x2`.
- Firmware and SDK code are largely MIPS16; the core is a compact
  microcontroller-class MIPS32, not a 4Kc application core.

## Current phone state (end of last session)

The watchdog test left the phone not enumerating (`device not accepting
address`, `unable to enumerate USB device`). It needs a power cycle; boot and
hold `0` at the Mass Storage screen to get `1e04:0900` back.

## Monitor exec protocol (verified from ROM)

`boot_HstCmdBasicHandler` (0x81e01628) does, for every exec:

1. saves/restores `0x01a01014`
2. `boot_FlushDCache(1)` - full D-cache writeback/invalidate
3. queues event **`0xff000004`** (start)
4. loads `0x01c000a0`; if it is `0xff`, calls `boot_HstMonitorX`
5. queues event **`0xff000005`** (done) when the payload returns

`boot_HstMonitorX` (0x81e002d0):

```
sp   = *(0x01c000a8)   # only if non-zero
a0   = *(0x01c000ac)   # payload argument
cache 0x2              # D-cache invalidate (NOT the I-cache)
jalr *(0x01c000a4)
*(0x01c000b0) = $v0
```

So: **wait for `0xff000005` to know a payload returned.** It is a one-slot
mailbox and can be dropped if the start event has not been consumed yet.

The I-cache is *not* invalidated by the ROM path. After a cold power cycle the
I-cache is empty, so the first execution from a new PSRAM address is safe.

Because exec is synchronous, the monitor does **not** service USB while a
payload runs. A long-running payload therefore cannot be fed keystrokes over
the monitor. The working pattern is one command per run, with PSRAM as a
mailbox:

| Physical | KSEG1 | Use |
|---|---|---|
| `0x02680000` | `0xa2680000` | command string, NUL terminated (512 B) |
| `0x02681000` | `0xa2681000` | output string, NUL terminated (8 KiB) |
| `0x02683000` | `0xa2683000` | state: `[0]` magic, `[1]` LCD row, `[2]` seq, `[3]` status |

`arg` bits used by the stage-0 image:

| Bit | Meaning |
|---|---|
| `0x0000_000f` | stage low byte |
| `0x1000` | use the PSRAM stack (`0xa2600000`) |
| `0x2000` | guided keypad capture |
| `0x4000` | on-phone interactive shell (infinite) |
| `0x8000` | PC remote command (read CMD, write OUT, return) |
| `0x8000_0000` | echo the argument back as the marker |

A remote command run returns marker `0x5a00f000 | (seq & 0xfff)`, so a changed
marker proves the run happened even if the one-slot done event is dropped.

## Keypad controller (`0x01a05000`)

| Offset | Meaning |
|---|---|
| `+0x00` | key bitmap word 0 (keys 0..31) |
| `+0x04` | key bitmap word 1 (keys 32..63) |
| `+0x0c` | scan configuration (written by `hal_KeyOpen`) |
| `+0x14` | interrupt/status source (low 3 bits) |
| `+0x18` | enable (write 1) |

`DM_KeyInit` calls `hal_KeyOpen(0xf0, 16)`. The bitmap can be polled directly;
no interrupt setup is needed.

## Things that reset the phone

- Touching the UART (`0x01a15000`) while in USB monitor mode may hit a gated
  clock and bus-error. Do not use it until its clock is confirmed on.
- Stopping the watchdog (writing `0x10` to `0x01a02008`) turns any later fault
  into a permanent hang. Feed it (`0x00010000`) instead.
- `0x01a0200c` is the WDT load register (`hal_TimWatchDogSetPeriod` writes
  `period << 1` here), not a scratch register.

## Exception vectors: what actually happens (measured)

These are hard-won measurements; do not repeat the dead ends.

### Register discipline

- **Never clobber `$26`/`$27` (k0/k1) from a payload.** The ROM monitor's exec
  stub keeps live state there. A payload that writes them appears to run, but
  the return to the monitor dies and the phone resets. Probe `vhkreg` (k0/k1)
  resets; `vhfull` (t0/t1, identical logic) works.
- The core uses the **MIPS-I exception model**: the monitor's own handler ends
  in `jr k0; rfe` (`0x42000010`). Returning from a trap without executing `rfe`
  leaves interrupts disabled, so the monitor can no longer service USB and the
  watchdog resets the phone.
- MIPS-I load-delay slots are real: a `nop` is required after `lw`/`mfc0`
  before the loaded register is used.

### Vector results

A position-independent handler plus a 4-word trampoline
(`lui t2,hi; ori t2,t2,lo; jr t2; nop`) was installed with the XCPU cache
flush (`0xbc000000`, `0xbc000002`) at every plausible location:

| Location tried | Result |
|---|---|
| `0x80000080/0x100/0x180/0x200` (PSRAM window) | reset |
| `0x80004c00`, `0x80004b80`, `0x80004c80` | reset |
| real intsram `0x81c00000/0x80/0x100/0x180/0x200/0x380/0x400` | reset |
| grid `0x80000000..0x80000800` step `0x80` | reset |
| **`0x81c00280`** (intsram, BEV=0 vector) | **works** once the page-spy watch is cleared |

Crucially, calling `0x80000080` **directly** (`vecdirect`) works: the stub
executes, the handler runs, and the monitor returns normally. So the
trampoline, the handler, `rfe` and the cache flush are all correct — the
hardware simply never fetches them on a real `syscall`.

Conclusion (now **superseded** by the page-spy finding below): those resets were
not "wrong vector" — they were the XCPU debug write-watch aborting the store to
`0x81c00280`.

### Exception vector: SOLVED (verified)

The XCPU general-exception vector for `BEV=0` **is `0x81c00280`** (physical
`0x01c00280`, in system SRAM). The RTOS copies its IRQ handler there and sets
`Status=0xe001` (BEV=0). Proof on the C27i:

1. Disarm the page-spy watch on the vector (see below).
2. Install the 4-word trampoline at `0x81c00280`.
3. Execute a real `syscall`.
4. Handler reports `Cause=0x00000020` (ExcCode 8) and magic `0xdeadbeef`, then
   returns through `vec_after`; the monitor still answers `ping`.

Working recipe (all in `remote.c`):

```
page_spy_disarm6();                 /* *(u32*)0xa1a0c008 = 0x40 */
xcpu_cache_flush();
vec_put(0x01c00000u, 0x280u);       /* trampoline at 0x81c00280 */
xcpu_cache_flush();
```

`vec280x` implements this and reports `handler magic: 0xdeadbeef`,
`Cause: 0x00000020 (exc 8)`, readback `0x3c0aa250`, and `ping` still works.

### XCPU debug page-spy `0xa1a0c000` (the real blocker)

This undocumented block watches writes to critical regions and raises a fatal
exception (the stale RTOS handler then watchdog-resets) on any store inside a
watched range. Layout verified on the C27i:

| Offset | Meaning |
|---|---|
| `+0x00` | enable bitmap, **write-1-to-set** |
| `+0x04` | reads 0; not the clear register |
| `+0x08` | same bitmap, **write-1-to-CLEAR** |
| `+0x0c` | reads 0 |
| `+0x10 + n*0x10` | descriptor `{ start \| (mode<<30), end }` |

`hal_DbgPageProtectSetup(index, mode, start, end)` writes descriptor
`n+1`; `hal_DbgPageProtectEnable(region)` writes `1<<region` to `+0x00`.
Live mask after boot is `0x3ce` = regions {1,2,3,6,7,8,9}. Region 6 descriptor
is `{0x81c00280, 0x01c00660}` — exactly the exception handler. Mode 2
(bit 31) = write-watch; reads are allowed.

Disarming region 6: write `0x40` to `0xa1a0c008` (mask becomes `0x38e`).
The descriptors are also writable (`poke 0xa1a0c070 ...`), so the range can be
retargeted if desired. Both changes are volatile; a power cycle re-arms it.

### Memory map notes

- `0x80000000` is remapped by the monitor to **PSRAM `0x02000000`**, and the
  low part of `0xa0000000` aliases the same memory. Writes to `0xa0000080`
  therefore land in PSRAM, not in a physical-0 boot window.
- Real internal SRAM is physical `0x01c00000` (KSEG1 `0xa1c00000`); the exec
  mailbox at `0x01c000a0` is live there. Its contents look compressed/encrypted,
  so the monitor does not execute plainly from it.
- `0xa1a00000..0x0c` is a system-control block (`0x0000aacf`, `0x7dffffff`,
  `0x7dffffff`, `0x80fffffc` in monitor mode). The boot code programs it before
  `j 0x800019c`; its exact semantics are still unknown.
- The ROM `_boot_IrqHandler` at `0x81e00180` is the `BEV=1` handler; its
  `boot_IrqDispatch` only services USB and otherwise loops. `BEV=0` (the RTOS
  and our payload) uses `0x81c00280`.
