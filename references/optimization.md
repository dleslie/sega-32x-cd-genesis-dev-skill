# SH-2 and 68000 Optimization Playbook (Genesis, 32X, & Sega CD)

Apply these rules when profiling shows performance bottlenecks, framerate drops, or when optimizing for 60 fps. Always prioritize correctness first: optimize against green automated test suites (`test-host`, headless emulator tests) to prove no behavior or visual regressions occur.

---

## 1. The SH-2 Cost Model & Architecture Realities

- **No Fast Hardware Divide:** Division (`/`) and modulo (`%`) on the SH-2 do not have single-cycle hardware instructions. 32-bit division requires 30–40 cycles; 64-bit division emits slow libgcc `__divdi3` helper calls. Avoid runtime divides in loops entirely.
- **Multiplication is Cheap-ish; Shifts are Cheapest:** Single-cycle 32-bit multiplication (`dmuls.l`, `mul.l`) is fast, but bitwise shifts (`shll`, `shlr`, `shld`) are single-cycle and zero-cost when scheduled. Always prefer `<<`, `>>`, `&` over `*`, `/`, `%` by powers of two.
- **Small On-Chip Cache (4 KiB per Core), Massive SDRAM Penalty:** Each SH-2 has a 4 KiB direct-mapped cache. A cache miss to SDRAM incurs 10–14 bus wait cycles. Keep inner loops tight and data structures cache-line aligned (16 bytes).
- **Two Hitachi SH-2 Cores @ ~23 MHz:** Offloading independent work to the Slave SH-2 immediately halves elapsed wall-clock time for that phase.
- **Fillrate & Framebuffer Bottlenecks:** The 32X framebuffer at `0x24000000` is uncached I/O memory. Writing 320×224 pixels (~72 KiB) consumes significant bus cycles. Fillrate and overdraw are far more often the performance wall than CPU arithmetic.

---

## 2. Core Optimization Rules (Priority Order)

### 1. Hoist Invariant Calculations Out of Loops
Compute anything that does not change per iteration once before the loop begins:
- Array base pointers, stride calculations, and struct member offsets.
- Camera basis vectors, perspective focal scalars, and lighting direction dot products.
- Function calls that return constant values per frame.

### 2. Precompute Lookup Tables (LUTs) in ROM
Never compute trigonometric functions, logarithms, color blends, or division at runtime:
- Trig (`sin_table`, `cos_table`, `atan2_table`).
- Reciprocals for projection division (`recip_table`).
- Color ramps, palette translation tables (TRN), and shade maps.
- Pack tables into ROM as `const` arrays so they consume zero SDRAM.

### 3. Bit-Shift and Mask Instead of Division/Modulo
- Replace `x / 64` with `x >> 6`.
- Replace `x % 64` with `x & 63`.
- Replace `x * 8` with `x << 3`.
- Divide by non-power-of-two constants via precomputed reciprocal multiplication and shifts.

### 4. Use Fixed-Point Arithmetic (Never Float) in Hot Paths
- Standard format is **16.16 fixed point** (`int32_t` with 16 fractional bits).
- Multiplication: `(int32_t)(((int64_t)a * b) >> 16)`.
- Core simulation must be float-free so desktop host tests and console builds produce bit-identical results.

### 5. Offload Discrete Work Phases to the Slave SH-2
Split frame processing into stages and let the Slave SH-2 execute one while Master SH-2 processes the next:
- Slave Stage: Audio mixing (PWM), framebuffer clearing, floor/ceiling plane rasterization, or raycasting columns.
- Master Stage: Game simulation, AI ticks, collision detection, and sprite rasterization.
- Synchronize via `COMM` register handshakes with bounded wait timeouts.

### 6. Shrink the Work, Not Just the Code
- **Render Narrow / Lower Resolution:** Render an internal buffer of 160×112 and let hardware line-doubling expand it to 320×224.
- **Cap Draw Distance & Frustum Cull Early:** Discard offscreen vertices and objects before performing sorting or rasterization setup.
- **Cull Backfaces and Occluded Spans:** Never write pixels that will be overwritten.

### 7. Reduce Cache Pressure & Align Memory
- Align hot buffers and DMA structures to **16-byte cache line boundaries**.
- Mark shared routines with cache alignment attributes:
  ```c
  #define ATTR_DATA_CACHE_ALIGN __attribute__((section(".sdata"), aligned(16), optimize("O2")))
  ```
- Keep hot data structures compact to fit inside 4 KiB cache.

### 8. Batch Writes Using 32-Bit Aligned Transfers
- In 8bpp indexed mode, never write single bytes in loops. Pack four 8-bit pixels into a 32-bit `uint32_t` word and store using aligned 32-bit writes (`mov.l`).
- Reduces memory store transactions by 4×.

---

## 3. Eliminating the Runtime Divide (Software 3D & Projection)

The perspective divide `screen_x = (world_x * focal) / z` is the classic projection bottleneck. Replace runtime division with a **reciprocal table**:

### Precomputing the Reciprocal Table
Generate a table at build time covering the valid depth range:
```c
// RECIP_SH = 22, z shifted by 12 bits to form index k
#define RECIP_SH 22
const uint32_t recip_table[4096] = { /* (1 << RECIP_SH) / k */ };
```

### Fast Projection Multiply
```c
uint32_t k = (uint32_t)(z >> 12);
if (k < 4096 && k > 0) {
    uint32_t inv_z = recip_table[k];
    screen_x = 160 + (((world_x * focal) >> 12) * inv_z >> RECIP_SH);
    screen_y = 112 + (((world_y * focal) >> 12) * inv_z >> RECIP_SH);
}
```
This replaces two expensive 32-bit hardware divides per vertex with single-cycle multiplications and shifts.

### Scanline / Depth Slice Divide Hoisting
When multiple points share the same depth coordinate (such as horizontal spans or terrain slices):
```c
int rf = (FOCAL << 12) / zz;         /* Perform ONE divide for the entire scanline */
for (int x = x0; x <= x1; x++) {
    sx = 160 + (((wx[x] >> 8) * rf) >> 12);  /* Per-pixel: multiply + shift */
}
```

### Eliminate Hidden 64-Bit Divides (`__divdi3`)
Writing `(dx << 16) / dy` where operands are `int32_t` causes GCC to promote the numerator to a 64-bit integer, generating a call to `__divdi3` (software 64-bit division).
- Replace with reciprocal table lookups:
  ```c
  int32_t inv_dy = div_recip_table[dy];
  int32_t slope = ((int64_t)dx * inv_dy) >> RECIP_SH;
  ```

---

## 4. The 60/n VBlank Quantization Model

Because `Mars_FlipFrameBuffers(1)` waits for VBlank, frame times on the 32X and Genesis are **strictly quantized to integer multiples of the VBlank period**:

$$\text{FPS} = \frac{60}{n} \quad (60, 30, 20, 15, 12, 10\dots)$$

- If a frame takes 1.01 VBlank intervals to render, the game drops immediately from **60 fps to 30 fps** (a 50% drop, not a 1% drop).
- If a frame takes 2.01 VBlank intervals, the game drops from **30 fps to 20 fps**.
- **Practical Implication:** Optimization is about getting below the next VBlank boundary. A micro-optimization that saves 5% of CPU time will show zero difference on an FPS counter if the frame does not cross a VBlank threshold, yet it provides crucial headroom against worst-case drops.

### Measuring Sub-VBlank Slack with Headroom Ballast
Because FPS is quantized, implement a **headroom probe** (`make headroom`):
- Inject calibrated dummy loop iterations (ballast) into the main loop.
- Measure how many ballast iterations the engine absorbs before dropping to the next VBlank step ($n \to n+1$).
- This provides a continuous metric to measure optimizations that do not cross step boundaries.

---

## 5. Dirty-Rectangle Rendering with Double Buffering

On the 32X, clearing and redrawing 320×224 pixels every frame consumes ~72 KiB of uncached writes. For scenes with static backgrounds (dungeon floors, UI panels, HUDs), use dirty-rectangle caching:

1. **Static Background Cache:** Pre-render static scenery (walls, floors, board) once into an offscreen SDRAM buffer `s_bg`.
2. **Double-Buffer Dirty Lists (`s_dirty[2]`):**
   - The 32X alternates between Framebuffer 0 and Framebuffer 1.
   - An entity rendered at $(x, y, w, h)$ on frame $N$ dirties Framebuffer 0.
   - On frame $N+1$, the entity is rendered to Framebuffer 1.
   - On frame $N+2$, Framebuffer 0 is displayed again: the old rectangle from frame $N$ must now be restored!
   - Maintain independent dirty lists per buffer:
     ```c
     typedef struct { int16_t x, y, w, h; } DirtyRect;
     static DirtyRect s_dirty[2][MAX_DIRTY];
     static int s_ndirty[2];
     ```
3. **Per-Frame Restoration Loop:**
   ```c
   int buf_idx = current_buffer_index;
   // 1. Restore pixels from cached background for all rects dirtied 2 frames ago
   for (int i = 0; i < s_ndirty[buf_idx]; i++) {
       restore_rect_from_bg(s_dirty[buf_idx][i]);
   }
   s_ndirty[buf_idx] = 0;

   // 2. Draw moving actors and record their new rectangles
   for (int i = 0; i < num_actors; i++) {
       draw_actor(&actors[i]);
       record_dirty_rect(buf_idx, actors[i].x, actors[i].y, actors[i].w, actors[i].h);
   }
   ```
   Reduces steady-state pixel writes from ~72,000 to <5,000 per frame (a 14× reduction).

---

## 6. Rasterization Optimization Checklist (Proven in Production)

1. **Precompute Polygon Edge Slopes:**
   - In polygon/quad rasterizers, never compute `dx/dy` per scanline using division. Compute edge slopes once per primitive in 16.16 fixed point and step scanlines with addition.
2. **Scanline Shared-Edge Strips:**
   - When rasterizing contiguous terrain or road segments, share boundary vertices so walking edges requires one slope calculation instead of two separate triangles.
3. **Span Function Inlining:**
   - In software renderers drawing thousands of horizontal spans per frame, function call overhead, parameter passing, and re-clipping consume >50% of CPU time. Inline horizontal span drawers directly into the rasterizer.
4. **4-Pixel-Aligned Memory Writes:**
   - Ensure horizontal span widths and starting coordinates align to 4-byte boundaries. Blit spans using 32-bit writes (`uint32_t`) rather than byte-by-byte loops.
5. **Hardware Line Doubling (`HALF_HEIGHT`):**
   - Render 112 lines of height instead of 224 lines. Point pairs of display lines in the Mars VDP line table to the same buffer row. The hardware performs line doubling for free, saving 50% of software rendering cycles.

---

## 7. Recommended Compiler Flags

For Release Builds on 32X (SH-2) and Genesis (68000):
```makefile
CFLAGS_RELEASE := -Os -flto -fuse-linker-plugin -fomit-frame-pointer \
                  -ffunction-sections -fdata-sections -fno-common \
                  -ffast-math -funroll-loops -fno-align-loops -fno-align-jumps \
                  -fno-align-labels
LDFLAGS_RELEASE := -Wl,--gc-sections
```
*Exception:* Always compile timing-critical modules (PWM audio mixer, Z80 bus drivers, hardware handshake loops) separately with:
```makefile
CFLAGS_AUDIO := -O2 -fno-lto
```
to ensure linker optimizations do not alter delay cycles or loop timing.

---

## 8. Runtime Hardware Telemetry & Stack Canary Watermarking (`profile.c`)

When pushing the 32X hardware to its limits, invisible stack overflows into static BSS memory and unpredictable bank thrashing cause intermittent bugs that are impossible to diagnose in post-mortem crashes. Deploy **Stack Canary Watermarking** (`assets/profile/profile.c`):

### A. Stack Canary Watermarking
1. **Canary Painting at Boot:**
   During hardware initialization, paint all unused 32X SDRAM between `__bss_end` and the top of the stack (`0x0603F000`) with a known 32-bit pattern:
   ```c
   #define D32_STACK_PAINT_CANARY 0x5A5A5A5Au
   void d32_profile_paint_stack(void);
   ```
2. **Runtime High-Water Mark Scan:**
   During the profiling tick, scan upward from `__bss_end` until encountering the first non-canary word. The distance from `__stack` to that address represents the exact peak stack consumption of the running system.
3. **Headroom Telemetry:**
   Subtracting `data + bss` and `stack_watermark` from total 256 KiB SDRAM yields exact remaining memory headroom:
   $$\text{Headroom} = 262,144 - (\text{BSS} + \text{Stack Watermark})$$

### B. Cycle Budgets & Telemetry Publishing
The profiler tracks 60 Hz frame budgets across all active processors:
- **Master SH-2:** 383,520 cycles per frame (23.01 MHz / 60)
- **Slave SH-2:** 383,520 cycles per frame
- **Genesis 68000:** 127,840 cycles per frame (7.67 MHz / 60)
- **Z80 Audio:** 59,660 cycles per frame (3.58 MHz / 60)

Publish real load to frontend harnesses and emulators via `MARS_SYS_COMM12`:
```c
/* Publish active load percentages (0..100) across COMM12 */
MARS_SYS_COMM12 = (uint16_t)((master_load_pct << 8) | slave_load_pct);
```
This enables frontend WebAssembly debuggers, headless test runners, and real hardware analyzers to report true CPU utilization and detect stalls with zero guessing.

---

## 9. Eliminating Multi-CPU Stalls, Selective LTO, & Hardware FRT Profiling

Real-world 32X frame-time bottlenecks rarely come from arithmetic alone; they come from **cross-CPU polling stalls**, **over-broad `-fno-lto` compiler flags**, and **FIFO starvation during parallel rendering**.

### A. Never Spin-Wait Across CPUs for Lightweight Simulation
Offloading small per-tick updates (like town NPC idle ticks or single-entity steps) from Master SH-2 to the 7.67 MHz 68000 over `MARS_SYS_COMM0` with a polling loop (`while (MARS_SYS_COMM0 != 0 && ++wait_cnt < 2000)`) wastes up to thousands of 23 MHz SH-2 cycles waiting on a slower bus, and risks falling back to local execution anyway.
- **Rule**: Keep lightweight simulation local on Master SH-2, and reserve 68000 `COMM0` requests for hardware-exclusive tasks (Z80/YM2612/PSG audio, VDP/joypad polling, and battery SRAM arbitration).

### B. Offload PWM Audio Refilling to a Hardware Timer IRQ (Zero Poll Contention)
Polling `MARS_PWM_MONO` inside Slave SH-2 rendering loops causes two failures during heavy parallel rendering (`0xFF10` / `0xFF20`):
1. The 3-entry 11,025 Hz PWM FIFO underruns between render chunks, producing choppy or slowed-down SFX.
2. Synchronous `COMM4` handshakes for SFX triggers force Master and Slave SH-2 to spin-wait on each other.

**Solution**:
1. **PWM Timer IRQ**: Configure the 32X PWM Timer (`TM = 3`, Vector 67 / IRL 6, ~272 us period @ 11,025 Hz) with an assembly trampoline (`_sec_pwm_irq` -> `d32_slave_pwm_isr()`) on the Slave SH-2 so the FIFO is fed deterministically even during full-frame rasterization.
2. **Lock-Free Uncached SDRAM SFX Ring**: Replace synchronous `COMM4` SFX triggers with an uncached SDRAM ring buffer (`0x26xxxxxx`) written by Master SH-2 and drained by Slave SH-2 inside the PWM ISR.
3. **SRAM Bus Arbitration**: Mask `MARS_INTMSK_PWM` across `0xFF01`/`0xFF02` SRAM bus pauses, write the DC midpoint (`1043` in `[1..2086]`) when `active_count == 0` to keep the FIFO bias-centered, and run a short settle loop after resuming ROM reads (`d32_slave_rom_resume()`) to avoid back-to-back SRAM probe races.

### C. Selective `-flto` vs `-fno-lto` & Linker Memory Bounding
Applying `-fno-lto` across gameplay and world-generation translation units prevents cross-module inlining and bloats the fixed code ROM window.
- **Selective LTO**: Compile core/gameplay C files with `-Os -flto` for compact size and cross-TU inlining, and restrict `-fno-lto` strictly to translation units that touch 32X MMIO registers, `COMM` handshakes, PWM FIFO, IRQ handlers, or volatile-stripped VDP framebuffers (`screen.c`).
- **Explicit Linker Bounds**: Bound `mars.ld` `rom` `LENGTH` to the fixed non-banked window (e.g., `0x00300000` for 3 MiB) and enforce the clean-room code ROM symbol ceiling (`_l1_assets_start`) at link time so overflows fail immediately rather than corrupting banked assets.

### D. Hardware Cycle Telemetry via SH-2 Free-Running Timer (FRT)
To measure true Master/Slave active vs. idle cycles without guesswork or emulator-only hacks, use the built-in Hitachi SH-2 Free-Running Timer:
```c
#define SH2_FRT_FRCH    (*(volatile uint8_t *)0xFFFFFE12)
#define SH2_FRT_FRCL    (*(volatile uint8_t *)0xFFFFFE13)
#define SH2_FRT_TCR     (*(volatile uint8_t *)0xFFFFFE16)

static inline void sh2_frt_init(void) {
    SH2_FRT_TCR = 0x00; /* Clock source = phi/8 (~2.88 MHz; 1 tick = 8 SH-2 cycles) */
}

static inline uint16_t sh2_frt_read(void) {
    uint16_t hi = (uint16_t)SH2_FRT_FRCH;
    uint16_t lo = (uint16_t)SH2_FRT_FRCL;
    return (hi << 8) | lo;
}
```
Subtracting `sh2_frt_read()` snapshots around render/tick phases (`(uint16_t)(end - start) * 8`) gives cycle counts on real hardware. When profiling with the SH7604 Watchdog Timer (`WTCSR = 0xA527`, interval mode `CKS = 7`), physical 32X silicon clocks `WTCNT` at **`phi/8192`** (`SH2_WDT_SHIFT = 13`, `356 us/tick` @ 23.01 MHz, wrapping every `91.14 ms`) — always calibrate against real 60 Hz VBlank rather than assuming an emulator's `phi/4096` rate.

---

## 10. Real-32X Silicon Performance Playbook

Emulators (`ares` pure interpreter and PicoDrive) dramatically underreport external bus contention, VDP DRAM read stalls, and 4 KiB L1 cache thrashing. See `references/real-hardware-vs-emulators.md` for the full 14-point silicon divergence matrix and assembly templates; apply these rules whenever tuning frame times on physical hardware:

1. **Back Off Inside Uncached Spin Loops (`sh2_bus_relax`)**: Never spin tightly on uncached `MARS_SYS_COMM*` or `MARS_VDP_FBCTL` registers. Insert an L1-cached register-only `dt`/`bf` backoff loop (`sh2_bus_relax(16..64)`) between bus reads so the peer SH-2 and PWM audio retain external bus bandwidth.
2. **Never Bulk-Read VDP DRAM (`0x24000000`)**: VDP framebuffer writes go through a 4-word write FIFO, whereas reads bypass it and contend with VDP scanout/DRAM refresh (`~4–8x` slower than writes). Replace full-frame VDP reads with SDRAM dirty cell tracking + `SCROLL` 512-byte-stride line-table rings, transferring only changed 4-byte-aligned horizontal runs via assembly `mov.l` quads (`sh2_copy_rect4`). In split-screen, update only the active `HCOUNT` viewport's line-table entries when a camera moves.
3. **Preserve Slave 4 KiB L1 I-Cache in the PWM ISR**: Keep the 22 kHz PWM ISR entry as a tiny leaf fast-path (`< 256 B`, zero `r8..r14` spills) that handles idle DC midpoint writes (`CYCLE = 1044`, midpoint `522` / `0x020A`) inline and tail-calls an `__attribute__((noinline))` slow mixer only when voices or music are active.
4. **Prioritize SDRAM Wall/Tile Cache Capacity Over Per-CPU Pre-Shade Caches**: On real SH7604 write-through L1, small duplicate pre-shade caches in SDRAM thrash and fall back to wait-stated Cartridge ROM. Put spare SDRAM into larger biome wall/tile caches and pre-staged backdrops.
5. **Parallelize SDRAM Work or Disjoint Viewports, Never Shared Uncached ROM Sprites**: Splitting one viewport into horizontal Y-bands of uncached 16-bit ROM RLE + byte VDP writes makes both SH-2s stall on ROM wait states and the shared VDP FIFO. Keep shared-frame RLE serial on one CPU or parallelize SDRAM `mov.l` terrain/wall strips and completely disjoint split-screen viewports.
6. **Gate `Overwrite16` vs RLE by Real Opacity (`>= 62.5%`) & Coalesce SSF Banks**: `0x00` bytes written to VDP Overwrite Image (`0x24020000`) still consume VDP FIFO slots; restrict `Overwrite16` to dense sprites (`opaque >= h_trim * 10` per 16 px width) and keep sparse silhouettes as RLE. Pin active level tiles in Slot 6, manage Slots 5 + 7 as a 2-way LRU, and schedule draw calls in dependency-preserving bank-coalesced order to eliminate mid-frame `RV = 1` + `CCR` purges.
7. **Eliminate Parity Aliasing in Live Hardware Telemetry**: When double-buffering alternating viewports, sample telemetry at `div = 1` or odd frame divisors (`div = 5`) and aggregate counters across both buffers so heavy `FB0` or `FB1` frames are never hidden.
