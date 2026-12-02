# Physical Sega 32X Silicon vs. PicoDrive and `ares` (Performance & Hardware Truths)

Emulators catch logic bugs, missing palettes, and coarse memory violations, yet **both PicoDrive and `ares` fail to reproduce major physical Sega 32X silicon bottlenecks and interrupt/bus hazards**. A 32X engine that runs smoothly at 30–60 FPS in `ares-harness` (even in pure SH-2 interpreter mode) or PicoDrive can collapse to single-digit FPS, freeze in `COMM4` timeouts, or trap into unexpected exceptions when flashed onto real Mega Drive + 32X hardware via Mega EverDrive PRO.

This guide documents where **PicoDrive**, **`ares` (pure SH-2 interpreter)**, and **physical Sega 32X / Hitachi SH7604 silicon** diverge, along with verified fixes and copy-pasteable code patterns proven on real hardware.

---

## 1. Why Emulators Diverge from Physical Silicon

| Property | PicoDrive | `ares` (Pure SH-2 Interp) | Physical Sega 32X Hardware |
| :--- | :--- | :--- | :--- |
| **SH-2 4 KiB Cache Timing & Write-Through** | Ignored / coarse | Tag-accurate functional purge, optimistic SDRAM/ROM cycle costs | Strict 4 KiB direct-mapped L1, external wait states on miss, write-through stalls to SDRAM |
| **Shared SH-2 External Bus Arbitration** | Nearly free concurrent reads/writes | Coarse interleaving without full bus contention | Master SH-2, Slave SH-2, VDP DRAM refresh, and 68000 serialize on a single external bus |
| **VDP DRAM (`0x24000000`) Reads vs Writes** | Symmetric fast memory | Fast symmetric framebuffer access | Writes buffer through a **4-word VDP FIFO**; reads bypass the FIFO and stall (~4–8× slower than writes) |
| **Spurious Gate Array `IRL = 1` Interrupts** | Not asserted | Not asserted on idle `IRL` lines | Physical `~IRL0` idle level (`IRL = 1`, SH-2 Vector 64) fires immediately whenever `SR.I < 2` |
| **68000 `RV = 1` Cartridge ROM Lockout** | Coarse / forgiving | Enforces ROM window, forgiving timing | Setting `0xA15107` bit 0 (`RV = 1`) stalls **every** SH-2 Cartridge ROM fetch—including `VBR` vector reads |
| **SH7604 WDT Clock Divider (`CKS = 7`)** | Coarse | Often scaled like `phi/4096` (~178 µs) | `WTCSR = 0xA527` (`CKS = 7`) ticks at **`phi/8192`** (356.0 µs/tick @ 23.01 MHz, 91.14 ms 8-bit wrap) |
| **32X BIOS Checksum & Boot** | Usually skipped | Uses HLE/Mia boot or skips slow waits | Real 32X SH-2 boot ROM sums up to 4 MiB uncached ROM at boot whenever header `0x18E != 0` (~>2 s stall) |
| **Analog PWM Carrier & CRAM Snow** | Linear / digital audio, clean CRAM | Clean active CRAM writes | 11 kHz PWM carrier whines audibly through TV audio; active-display CRAM writes sparkle/drop pixels |

**Key Rule:** Keep `ares-harness` (pure SH-2 interpreter) as your automated correctness gate (`references/testing.md`), but always treat **physical hardware + live EDIO telemetry (`references/mega-everdrive.md`)** as the source of truth for bus bandwidth, cache footprint, IRQ safety, and frame pacing.

---

## 2. Master Divergence Matrix (14 Silicon Traps)

| # | Subsystem / Trap | PicoDrive Behavior | `ares` Behavior | Physical Sega 32X Silicon Reality | Verified Fix |
| :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | **Tight Uncached `COMM4` / `FBCTL` Spin Loops** | Executes with negligible bus penalty | Minimal impact on peer SH-2 | Tight uncached `MARS_SYS_COMM4` or `MARS_VDP_FBCTL` polling floods the external bus and starves the peer SH-2 (>1 s stalls reported during parallel passes) | Insert an **L1-cached register backoff** (`sh2_bus_relax()`) inside all poll loops |
| 2 | **Bulk VDP DRAM (`0x24000000`) Reads** | Same speed as RAM copy | Nearly symmetric read/write throughput | Reads bypass the 4-word VDP write FIFO and contend with VDP scanout/DRAM refresh (~15–40 cycles/dword); 30 KiB read costs ~10–20 ms | **Never bulk-read VDP DRAM** per frame; maintain SDRAM backing buffers or copy only sparse changed cell runs (`_sh2_copy_rect4`) |
| 3 | **16-Bit ROM RLE + Byte VDP Writes on Both SH-2s** | Dual-SH2 dispatch scales almost 2× | Shows modest/positive scaling | Slave + Master concurrently fetching uncached 16-bit ROM sprite RLE and writing unaligned VDP bytes contend on ROM wait states & VDP FIFO; 1-viewport Y-band parallelism runs *slower* than serial Master | Parallelize **SDRAM-resident** work (32-bit `mov.l` terrain/wall strips) or completely disjoint viewports with zero shared Slot 5/7 bank misses |
| 4 | **Oversized PWM ISR Evicting L1 Cache** | Zero I-cache eviction cost | Weak instruction-cache pressure | Inlining a >2 KiB multi-voice ADPCM/SFX mixer into a 22 kHz PWM ISR evicts half of the Slave's 4 KiB L1 cache on every interrupt (~9× CPU slowdown) | Keep ISR entry a tiny leaf fast-path (`< 256 B`) that handles idle DC midpoint inline and tail-calls `__attribute__((noinline))` slow mixing only when active |
| 5 | **Per-CPU SDRAM Pre-Shade Caches vs Large Wall Cache** | Caching helps or breaks even | Looks fast in interpreter | SH7604 write-through L1 misses + thrashing smaller biome wall caches in SDRAM triggers expensive Cartridge ROM fallbacks and cliffs on dense levels | Disable redundant SDRAM pre-shade caches; maximize SDRAM tile/wall cache budget and stage hot arches/backdrops directly in SDRAM |
| 6 | **SH7604 WDT (`WTCSR = 0xA527`) Calibration** | Coarse / differs per core | Easily misread 2× faster if assumed `phi/4096` | `WTCSR = 0xA527` (`CKS = 7`) on real SH7604 divides by **`8192`** (`SH2_WDT_SHIFT = 13`, `356 us/tick` @ 23.01 MHz), not `4096` | Always calibrate WDT accumulators with `SH2_WDT_SHIFT = 13`, `356 us/tick`, and cross-check sum of stages against hardware 60 Hz VBlank delta |
| 7 | **Spurious Idle `IRL = 1` (Vector 64)** | Not raised when idle | Not raised when `MARS_INTMSK = 0` | Real 32X Gate Array idle interrupt line asserts `IRL = 1`; with `SR.I == 0`, Slave/Master immediately jump to Vector 64 and halt if unhandled | Mask `SR.I` strictly just below your lowest active IRL (`0x50` on Slave for PWM `IRL=6`, `0x90` on Master for H-INT `IRL=10`), clear latches, and install `SEC_ERR_VEC` stubs |
| 8 | **Unmasked IRQs / Cached Code During `CCR` Purge** | Usually harmless | Catches some missing purges | Purging L1 (`0xFFFFFE92`) from cached `0x02xxxxxx` space or while PWM/H-INT IRQs fire executes garbage opcodes after `CE = 0` | Execute cache purge from **uncached `0x22xxxxxx`** with `SR.I = 15`, perform the 3-step `CCR` write (`0x00 -> 0x10 -> 0x01`) + `nop`s, then restore `SR` |
| 9 | **68000 `RV = 1` Cartridge Lockout Hazard** | Emulators rarely stall SH-2 `VBR` | Forgiving when `RV=1` is brief | While `MARS_DREQ_CTL_LO` bit 0 (`RV=1`) is set for SSF/SRAM/EDIO, **any** SH-2 ROM fetch (including IRQ vector fetches from `_pri_vbr`/`_sec_vbr`) stalls until bus lockup | Park Slave (`0xFF01 -> 0xFF02`) and wait Master **strictly inside SDRAM `.data`** (`0x06xxxxxx`) with `SR.I = 15` (`_slave_sdram_rom_pause`, `_master_sdram_comm0_tx_wait`) |
| 10 | **VDP `CRAM` Snow, `0x18E` Boot Stall, Z80/6-Btn Settling** | Clean CRAM; fast boot; instant Z80/pad reads | Clean CRAM; `ares` honors `RV`/checksum better | Writing `CRAM` outside `VBLK`/`PEN` sparkles; `0x18E != 0` on `>4 MiB` SSF ROMs triggers a >2 s BIOS checksum loop; missing Z80 `BUSREQ` before YM2612 init/mute hangs hardware; un-settled `TH` pad lines misread 6-button buttons | Gate `CRAM` writes inside VBlank; write `0x18E = 0x0000` on `>4 MiB` SSF ROMs; hold `Z80 BUSREQ` (`0xA11100`) around YM writes + reset (`0xA11200`); insert 4 `nop`s after `TH` toggle + `prev_phys = 0xFFFF` debounce |
| 11 | **11 kHz PWM Carrier Whine & Underrun DC Drift** | Clean PC audio output | Resampled digitally | Real CRT/TV analog chains reproduce an ~11.0 kHz whine cleanly and pop on sudden sample-to-0 drops when FIFO starves | Run PWM carrier at **`CYCLE = 1044`** (`~22,041 Hz` ultrasonic) with 2× linear interpolation from an 11,025 Hz mix, and linearly ramp back to DC midpoint (`522` / `0x020A`) on idle |
| 12 | **SSF Bank-Swap Thrashing (Mid-Frame Evictions)** | Negligible cost | Low/flat cost per switch | Every `Mars_SetBankPage()` parks Slave in SDRAM, sets 68K `RV=1`, and purges SH-2 caches; alternating entities across Slot 7 causes ~50–250 swaps/sec | Pin primary level tiles in **Slot 6**, manage **Slots 5 + 7 as a 2-way LRU** (`d32_map_slot57()`), and emit sprites in topological dependency-preserving bank-coalesced order |
| 13 | **`Overwrite16` vs RLE Opacity Threshold** | Byte/long writes cost similar | Interpreter blurs FIFO threshold | VDP Overwrite Image (`0x24020000`) writes `0x00` bytes without modifying pixels, but `0x00` still occupies the 4-word VDP FIFO and bus; sparse tiles lose to RLE | Gate dense masked tiles (`>= 62.5%` opaque pixels, `opaque >= h_trim * 10`) to `Overwrite16`, keeping sparse cornices as RLE |
| 14 | **Live Telemetry Parity Aliasing** | Continuous inspection | Fixed script frame points | In alternating-viewport or double-buffered pipelines, sampling every even number of VBlanks (`div = 2, 4, 6`) observes only `FB0` or only `FB1`, hiding half the frame costs | Sample with **`div = 1`** or **odd divisors** (`div = 5`), and aggregate hardware telemetry counters across both buffers |

---

## 3. Concrete Hardware-Proven Patterns & Examples

### Example 1: L1-Cached External Bus Backoff (`sh2_bus_relax`)

When either SH-2 spins on an uncached register (`MARS_SYS_COMM4`, `MARS_VDP_FBCTL`, `MARS_SYS_COMM0`), reading the bus at 23 MHz starves the other SH-2 and delays PWM/VDP transfers. Execute a pure register-only delay loop out of L1 I-cache between reads:

```c
/* Place in mars.h; compiles to 2 instructions running entirely inside 4 KiB I-cache. */
static inline void sh2_bus_relax(uint32_t iters)
{
#if defined(__sh__)
    if (iters == 0u) {
        return;
    }
    __asm__ volatile (
        "1:\n\t"
        "dt %0\n\t"
        "bf 1b\n\t"
        : "+r" (iters)
        :
        : "t"
    );
#else
    (void)iters;
#endif
}

/* Example usage inside VBlank flip and COMM4 completion waits: */
while ((MARS_VDP_FBCTL & MARS_VDP_FS) != want) {
    sh2_bus_relax(20u);
}
while (MARS_SYS_COMM4 != 0 && --timeout) {
    sh2_bus_relax(16u);
}
```

### Example 2: IRQ-Safe Cache Purge (`_sh2_purge_cache`) & SDRAM `RV = 1` Traps

Per the SH7604 manual, clearing/purging the unified cache (`CCR`) while executing from cached space or taking an interrupt while `CE = 0` corrupts execution. Similarly, **neither SH-2 may touch Cartridge ROM (nor ROM-resident `VBR` interrupt tables)** while the 68000 asserts `RV = 1`:

```gas
!-----------------------------------------------------------------------
! Uncached 3-step SH7604 cache purge/enable (place in mars_start.s)
!-----------------------------------------------------------------------
        .balign 4
        .global _sh2_purge_cache
_sh2_purge_cache:
        stc     sr, r2                  ! Save caller interrupt mask
        mov     #0xF0, r0
        extu.b  r0, r0                  ! Mask IRQs without disturbing M/Q/S/T bits
        or      r2, r0
        ldc     r0, sr
        mova    1f, r0
        mov.l   l_purge_uncached_or, r1 ! 0x20000000 (uncached 0x22xxxxxx ROM alias)
        or      r1, r0
        jmp     @r0
        nop
        .balign 4
1:
        mov.l   l_purge_ccr, r1         ! 0xFFFFFE92 (SH2_CCR)
        mov     #0x00, r0               ! 1. CE=0 (disable cache before purge)
        mov.b   r0, @r1
        nop
        mov     #0x10, r0               ! 2. CP=1, CE=0 (purge tags while disabled)
        mov.b   r0, @r1
        nop
        mov     #0x01, r0               ! 3. CE=1 (re-enable 4 KiB unified L1 cache)
        mov.b   r0, @r1
        nop
        nop
        ldc     r2, sr                  ! Restore caller interrupt mask
        rts
        nop

!-----------------------------------------------------------------------
! SDRAM-resident (.data -> 0x06xxxxxx) RV=1 wait helpers
!-----------------------------------------------------------------------
        .data
        .align  4
        .global _slave_sdram_rom_pause
_slave_sdram_rom_pause:
        stc     sr, r7                  ! Save caller SR interrupt mask
        mov     #-16, r0
        extu.b  r0, r0                  ! 0x000000F0 -> mask all IRQs (ROM VBR unsafe during RV=1)
        or      r7, r0
        ldc     r0, sr

        mov.l   l_sp_intmsk_lo, r5      ! 0x20004001 (MARS_INTMSK)
        mov.b   @r5, r0
        and     #0xFE, r0               ! Clear bit 0: mask MARS_INTMSK_PWM
        mov.b   r0, @r5

        mov.l   l_sp_pwm_clr, r6        ! 0x2000401C (MARS_SYS_PWM_CLR)
        mov     #1, r0
        mov.w   r0, @r6                 ! Clear any pending PWM IRQ latch

        mov.l   l_sp_comm4, r1          ! 0x20004024 (MARS_SYS_COMM4)
        mov.l   l_sp_ff02, r4           ! 0x0000FF02
        mov.w   r4, @r1                 ! Phase 2 ACK: Slave is now executing strictly from SDRAM

        mov.l   l_sp_pwm_mono, r2       ! 0x20004038 (MARS_PWM_MONO)
        mov.w   l_sp_mid, r3            ! 0x020A (522 = DC midpoint for CYCLE=1044)
1:
        mov.w   @r1, r0                 ! Poll MARS_SYS_COMM4 from SDRAM
        extu.w  r0, r0
        cmp/eq  r4, r0
        bf      4f                      ! Exit once Master posts 0xFF03 (or clears COMM4)
        mov.w   @r2, r0                 ! Keep PWM FIFO fed with DC midpoint bias
        cmp/pz  r0
        bf      2f
        mov.w   r3, @r2
2:
        mov     #16, r0                 ! Register-only backoff (~48 cycles) before next COMM4 poll
3:
        dt      r0
        bf      3b
        bra     1b
        nop
4:
        mov     #1, r0
        mov.w   r0, @r6                 ! Clear PWM IRQ latch before re-enabling IRL 6
        mov.b   @r5, r0
        or      #1, r0                  ! Re-enable MARS_INTMSK_PWM
        mov.b   r0, @r5
        mov     #0, r0
        mov.w   r0, @r1                 ! Phase 4 ACK: clear COMM4 after exit
        ldc     r7, sr                  ! Restore caller interrupt mask
        rts
        nop
```

### Example 3: Per-Vector `SEC_ERR_VEC` Forensics & Exact `SR.I` Interrupt Masks

On physical 32X hardware, the Gate Array can hold `~IRL0` asserted at idle (`IRL = 1` -> **SH-2 Vector 64**). If `SR.I` is initialized to `0x00`, the Slave or Master traps cleanly in `ares` / PicoDrive (which leave idle `IRL = 0`) and immediately hangs on real hardware:

```gas
! Per-vector Slave SH-2 fault stubs recording exact vector + stacked PC into uncached D32SlaveProf
        .macro  SEC_ERR_VEC num
_sec_err_v\num:
        bra     _sec_err_common
        mov     #\num, r0
        .endm

        .irp    v,4,5,6,...,64,65,66,68,69,70,71
        SEC_ERR_VEC \v
        .endr

_sec_err_common:
        mov.l   l_sec_prof, r1
        mov.l   l_sec_uncached, r2      ! 0x20000000 -> uncached 0x26xxxxxx SDRAM
        or      r2, r1
        mov.b   r0, @(15, r1)           ! Capture failing SH-2 vector index (e.g. 64 for IRL=1)
        mov.l   @r15, r2                ! Stacked PC from hardware exception frame
        mov.l   r2, @(16, r1)           ! Inspect fault_pc against nm / map symbols
1:      bra     1b
        nop
```

Always clear stale boot interrupt latches before setting `SR.I`, and set `SR.I` strictly just below your lowest active IRL:

| CPU | Active IRQs | Hardware `MARS_INTMSK` (`0x20004001`) | Required `SR.I` Mask | Why |
| :--- | :--- | :--- | :--- | :--- |
| **Slave SH-2** | PWM Timer (`IRL 6`, Vec 67) | `MARS_INTMSK_PWM` (`0x01`) | **`0x50`** (`I = 5`) | Permits `IRL 6`, blocks spurious `IRL 1` (Vec 64) |
| **Master SH-2** | H-INT (`IRL 10`, Vec 69), V-INT (`IRL 12`, Vec 70) | `HINT \| VINT` (mode-dependent) | **`0x90`** (`I = 9`) | Permits H-INT/V-INT, blocks `IRL 1..8` |
| **Either (Critical)** | None (`CCR` purge / `RV = 1`) | Masked (`MARS_INTMSK_PWM` cleared during `RV = 1`) | **`0xF0`** (`I = 15`) | Prevents ROM `VBR` fetch while cache disabled or ROM unmapped |

### Example 4: Accurate SH7604 Watchdog Timer (`phi/8192`) Profiler

With `WTCSR = 0xA527` (`CKS = 7`), physical SH7604 hardware clocks `WTCNT` at **`phi / 8192`** (~`356.0 us/tick` @ 23.01 MHz, wrapping every `256 * 8192 = 2,097,152` cycles = `91.14 ms`):

```c
#define SH2_WDT_WTCSR           (*(volatile uint8_t *)0xFFFFFE80)
#define SH2_WDT_WTCNT           (*(volatile uint8_t *)0xFFFFFE81)
#define SH2_WDT_WRITE           (*(volatile uint16_t *)0xFFFFFE80)
#define SH2_WDT_SHIFT           13u    /* 8192 cycles per WTCNT increment */
#define SH2_WDT_US_PER_TICK     356u   /* 8192 / 23.01136 MHz */

static inline void sh2_wdt_init(void) {
    SH2_WDT_WRITE = 0x5A00u; /* Clear WTCNT */
    SH2_WDT_WRITE = 0xA527u; /* WT/IT=0 interval mode, CKS=7 (phi/8192) */
}

static inline uint32_t sh2_wdt_delta_cycles(uint8_t *prev_cnt) {
    uint8_t cur = SH2_WDT_WTCNT;
    uint8_t delta = (uint8_t)(cur - *prev_cnt);
    *prev_cnt = cur;
    return (uint32_t)delta << SH2_WDT_SHIFT;
}
```

### Example 5: Tiny Leaf PWM ISR + Out-of-Line Slow Mixer Split (L1 Cache Preservation)

Never allow your ADPCM/multi-voice mixer prologue to execute or live inline inside the 22 kHz PWM ISR. Put the idle fast-path in a tiny leaf ISR (< 256 B, zero `r8..r14` spills) and tail-call `__attribute__((noinline))` mixing only when voices or music are active:

```c
__attribute__((noinline))
static void slave_pump_audio_slow(void);

void d32_slave_pwm_isr(void) {
    uint16_t cmd = MARS_SYS_COMM4;
    if (cmd == 0xFF01u || cmd == 0xFF02u || cmd == 0xFF03u) {
        /* 68000 RV=1 pause active: feed neutral DC midpoint without touching Cartridge ROM. */
        while (!(MARS_PWM_MONO & MARS_PWM_FULL)) {
            MARS_PWM_MONO = D32_PWM_MIDPOINT;
        }
        MARS_SYS_PWM_CLR = 1;
        (void)MARS_PWM_CTRL;
        return;
    }

    D32SfxQueue *q = UNCACHED_SFX_QUEUE;
    D32MusicStream *mus = UNCACHED_MUSIC_STREAM;
    if (s_active_voice_mask == 0u && q->rd == q->wr &&
        mus->mode == 0u && s_pwm_has_pending == 0u) {
        /* Leaf idle fast-path preserves Slave SH-2's 4 KiB L1 I-cache during raster passes. */
        while (!(MARS_PWM_MONO & MARS_PWM_FULL)) {
            MARS_PWM_MONO = D32_PWM_MIDPOINT;
        }
        MARS_SYS_PWM_CLR = 1;
        (void)MARS_PWM_CTRL;
        return;
    }

    slave_pump_audio_slow(); /* Sibling tail call */
}
```

### Example 6: Sparse Cell-Run VDP Transfers (`_sh2_copy_rect4`) & Slot 5/7 2-Way LRU + Coalesced Scheduling

To mirror or copy dynamic VDP regions without paying full-screen VDP read wait-states (and without stealing > 20 KiB of SDRAM cache):

1. Track dirty `16x16` screen grid cells per frame (exposed scroll strips + dynamic entity rects + shifted old dirty rects + HUD overlay hash changes).
2. Compile set grid bits into 4-byte-aligned horizontal runs (`rx0 = (ox + c0 * 16) & ~3`, split at ring wrap `ry0`) copying only changed pixels via assembly `mov.l` quads (`sh2_copy_rect4`):

```gas
! void sh2_copy_rect4(volatile uint8_t *dst, const uint8_t *src,
!                     int dims_packed, int strides_packed)
! dims_packed    = ((w_dwords << 16) | (nrows & 0xFFFF))
! strides_packed = (((dst_stride - w_dwords * 4) << 16) | ((src_stride - w_dwords * 4) & 0xFFFF))
        .align  4
        .global _sh2_copy_rect4
_sh2_copy_rect4:
        exts.w  r6, r0
        cmp/pl  r0
        bf      .Lcr4_early
        swap.w  r6, r0
        exts.w  r0, r0
        cmp/pl  r0
        bf      .Lcr4_early
        mov.l   r8, @-r15
        mov.l   r9, @-r15
        mov.l   r10, @-r15
        mov.l   r11, @-r15
        mov     r0, r11                 ! w_dwords
        extu.w  r6, r10                 ! nrows
        exts.w  r7, r9                  ! src_pad
        swap.w  r7, r8
        exts.w  r8, r8                  ! dst_pad
.Lcr4_row:
        mov     r11, r3
        shlr2   r3                      ! w_dwords >> 2 -> 16-byte chunks
        tst     r3, r3
        bt      .Lcr4_tail_chk
.Lcr4_q4:
        mov.l   @r5+, r0
        mov.l   @r5+, r1
        mov.l   @r5+, r2
        mov.l   @r5+, r7
        mov.l   r0, @r4
        mov.l   r1, @(4, r4)
        mov.l   r2, @(8, r4)
        mov.l   r7, @(12, r4)
        dt      r3
        bf.s    .Lcr4_q4
         add    #16, r4
.Lcr4_tail_chk:
        mov     r11, r0
        and     #3, r0
        tst     r0, r0                  ! NOTE: SH-2 `and #imm, r0` does NOT set T! Test explicitly.
        bt      .Lcr4_next_row
        mov     r0, r3
.Lcr4_t1:
        mov.l   @r5+, r0
        mov.l   r0, @r4
        dt      r3
        bf.s    .Lcr4_t1
         add    #4, r4
.Lcr4_next_row:
        add     r8, r4
        dt      r10
        bf.s    .Lcr4_row
         add    r9, r5
        mov.l   @r15+, r11
        mov.l   @r15+, r10
        mov.l   @r15+, r9
        mov.l   @r15+, r8
.Lcr4_early:
        rts
        nop
```

For multi-bank sprites beyond 4 MiB SSF capacity, keep **Slot 6 pinned read-only** to the active level tileset/object sheet, manage **Slots 5 + 7 as a 2-way LRU**, and schedule depth-sorted draw items with an overlap-safe topological bank-coalesced order (`d32_schedule_depth_bank_order`): emit non-overlapping ready entities whose bank is already resident (Slot 6 > MRU slot > LRU slot) before evicting to the most-frequent missed bank.

### Example 7: 512-Byte-Stride VDP Line-Table Ring Canvas (`SCROLL`) & 2P Split-Screen H-INT Shift

Instead of clearing/redrawing full framebuffers, point a `512 x ring_h` VDP VRAM ring buffer through the 256-word **32X VDP Line Table** (`MARS_FRAMEBUFFER[0..255]`). Panning moves `ox`/`oy`, redraws only exposed `(dx, dy)` perimeter border strips + moved dirty rects, and shifts by `ox & 1` via `MARS_VDP_SHIFT` at `V-INT` (resetting shift to `0` for fixed HUD rows at `H-INT`).

For 2-player cooperative split-screen, chain 3 `MARS_SYS_HCOUNT` interrupts inside `_pri_vint_irq` and `_pri_hint_irq` to switch cleanly across P1 viewport (`ox1 & 1`) -> P1 HUD + divider (`shift = 0`) -> P2 viewport (`ox2 & 1`) -> P2 HUD (`shift = 0`):

```gas
! V-INT arms Stage 0 (HCOUNT = 90) and P1 front-FB scroll shift
! H-INT Stage 0 (line 91): reset shift=0 for P1 HUD + y=111 divider, arm HCOUNT = 20
! H-INT Stage 1 (line 112): load P2 front-FB shift, arm HCOUNT = 91
! H-INT Stage 2 (line 204): reset shift=0 for P2 HUD, arm HCOUNT = 255 until next VBlank
```

When only one player's `HCOUNT` viewport moves, update **only that half's Line Table entries** (`s_2p_lt_ox[fb][half]`) rather than rewriting all 256 words per flip.

---

## 4. Hardware-in-the-Loop Profiling Checklist (`medpro_bridge`)

Before tagging any real-32X optimization milestone:
1. Build and pass Tier 1 (`test-host`) and Tier 2 (`ares-harness` pure SH-2 interpreter) first (`references/testing.md`).
2. Flash full ROM once via `/api/flash`, then iterate fast (< 5 s) using `/api/patch-code` (`<= 512 KiB` Page-0 update; `references/mega-everdrive.md`).
3. Stream live telemetry with **`div = 1`** or an **odd frame divisor** (`div = 5`) and verify zero hardware faults across every scene/state:
   - `fault_vec == 0` (`SF = 0:0x00000000`)
   - `bank_timeouts == 0` and `slave_timeouts == 0` (`TO = 0`)
   - Both `m_ccr == 0x01` and `s_ccr == 0x01` (`C:01/01` cache enabled)
   - `stack_b` headroom safe (`__bss_end` well below `0x0603C000`)
   - Sum of phase `us` + `audio_us` + `vblank_wait_us` reconciles cleanly against `frame_ms` (any missing ms gap indicates unmeasured DRAM/mirror/bus stalls).
