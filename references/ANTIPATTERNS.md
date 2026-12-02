# Antipatterns & "Don't Do This" in Sega Genesis, Sega CD, and 32X Development

This document catalogs anti-patterns, common architectural pitfalls, false assumptions, and explicit "Don't Do This" rules discovered across hardware documentation, compiler toolchains, landmark disassemblies, and production ports (DOOM 32X Resurrection, Virtua Racing 32X, Sonic 1, SGDK, and Haroldo-OK ports).

---

## 1. Toolchain, Build, & Compiler Antipatterns

### ❌ Don't Link Mismatched Prebuilt `libmd.a` (The LTO Trap)
- **Symptom:** The ROM compiles and links cleanly, boots, and draws background tiles, but **sprites never move and game state appears completely frozen**; writes to RAM globals silently fail to persist while direct VDP register writes work.
- **Cause:** SGDK's prebuilt `libmd.a` carries Fat-LTO bytecode tied to the exact GCC release that built it. Linking against a slightly different GCC version (or attempting to bypass linker version errors with `-fno-lto`) extracts incompatible object code where `.data` initialization copy routines and DMA queue flush loops silently break.
- **Rule:** **Never link a prebuilt `libmd.a` with a different compiler version.** Always rebuild `libmd.a` from source using your exact host/cross compiler (`make -f makelib.gen release`).

### ❌ Don't Use Debian/Ubuntu's Default `-lgcc` on Motorola 68000
- **Symptom:** Game crashes with an Illegal Instruction (Line-F / Line-A) or reset loop when performing 32-bit division or multiplication.
- **Cause:** Debian/Ubuntu's `gcc-m68k-linux-gnu` builds `libgcc.a` targeting the 68020+ architecture by default. Helpers like `__divsi3` use 32-bit branch instructions (`bsr.l`) that do not exist on the base 68000.
- **Rule:** Explicitly link SGDK's 68000-safe `$GDK/lib/libgcc.a` *after* `libmd.a` on the link line instead of `-lgcc`.

### ❌ Don't Emit GNU Build IDs into Genesis Cartridge ROMs
- **Symptom:** Linker errors: `section .note.gnu.build-id LMA [0x00000000...] overlaps section .text`.
- **Cause:** Modern GCC/binutils inserts an ELF `.note.gnu.build-id` at address 0, colliding with the 68000 exception vector table.
- **Rule:** Always pass `-Wl,--build-id=none` when linking 68000 Genesis ROM binaries.

### ❌ Don't Compile Timing-Critical Audio/DMA Handlers or Framebuffer Routines with Global `-flto`
- **Symptom:** Audio sample playback buzzes or crackles, and graphics routines exhibit dropped pixel stores or invisible UI boxes across release builds.
- **Cause:** Whole-program Link-Time Optimization (`-flto`) reorders memory accesses, inlines delay loops, and alters cycle timing in critical FIFO-filling routines. Furthermore, when drawing code accesses 32X Framebuffer DRAM (`0x24000200`) via pointer parameters (`uint8_t *fb`) that lack the `volatile` qualifier across translation units, GCC 14+ LTO optimizes away or consolidates consecutive pixel stores.
- **Rule:** Isolate PWM mixers, Z80 driver feeds, hardware handshake files, and framebuffer drawing modules (`main_32x.c`, `slave_32x.c`, `mars_bank.c`, `game.c`, `screen.c`, `ui.c`, `font.c`, `md_coproc.c`) into separate translation units compiled with `-O2 -fno-lto`.

### ❌ Don't Omit Automated Header Dependency Generation (`-MMD -MP`)
- **Symptom:** Modifying struct definitions or constants in header files compiles successfully, but the resulting ROM exhibits bizarre memory corruption, desynchronized struct field offsets, or black screens because dependent C files were not recompiled.
- **Cause:** Hand-written Makefiles without automated dependency generation rely on manual object dependencies. When a shared header changes, Make does not rebuild dependent translation units, creating mismatched binary ABIs across `.o` objects.
- **Rule:** Always add `-MMD -MP` to compiler CFLAGS and include dependency fragments in your Makefiles:
  ```makefile
  SHFLAGS += -MMD -MP
  -include $(wildcard $(BUILD)/*.d)
  ```

---

## 2. 68000 & VDP (Genesis) Antipatterns

### ❌ Don't Rely on `MOVEA.L` to Set Condition Codes (CCR) on Motorola 68000
- **Symptom:** Sound driver track loaders or coprocessor loops intermittently crash, branch to incorrect routines, or hang in infinite loops immediately after checking pointer validity.
- **Cause:** On Motorola 68000, `movea.l addr, a0` (or `move.l addr, a0` which the assembler silently translates to `MOVEA`) **does not modify condition codes** (Zero, Negative, Carry, Overflow). An immediately following conditional branch (`beq.s`, `bne.s`, `bmi.s`) evaluates whatever stale flags were left by previous instructions!
- **Rule:** Never follow `movea` with a conditional branch testing zero/null. Either load pointers through a data register first (`move.l addr, d0; beq.s .is_null; movea.l d0, a0`) or perform an explicit test (`tst.l d0` or `cmpa.w #0, a0`).

### ❌ Don't Perform Narrowing Casts from Odd Memory Addresses
- **Symptom:** Address Error exception (red crash screen or emulator dump) on real hardware and cycle-accurate emulators, but runs fine in lax emulators.
- **Cause:** Extracting the integer portion of a custom fixed-point 32-bit struct field via `(s16)(val >> 8)` causes GCC 14+ to emit a 16-bit word load at an odd byte boundary (`offset + 1`). The 68000 strictly forbids word or long accesses to odd addresses.
- **Rule:** Always force values through a 32-bit data register before narrowing:
  ```c
  static inline int16_t fromfp(int32_t v) { return (int16_t)(v >> 8); }
  ```

### ❌ Don't Loop `VDP_setTileMapXY()` in Real-Time Loops
- **Symptom:** Severe framerate drops, dropped inputs, and tearing.
- **Cause:** Calling `VDP_setTileMapXY()` sends per-cell VDP commands over the 68000 bus, stalling the CPU on bus wait-states and blowing the vertical blanking window.
- **Rule:** Build tile attribute rows or rectangles into a contiguous RAM buffer and queue them using DMA (`VDP_setTileMapDataRect()` or `DMA_queue()`), or stream large worlds using SGDK's `MAP_*` engine.

### ❌ Don't Flood the DMA Queue During Active Display
- **Symptom:** Visual corruption, screen tearing, and severe audio stuttering/dropouts.
- **Cause:** The Genesis bus grants DMA highest priority, locking the 68000 out of memory and starving the Z80 audio driver from accessing the ROM/bus to feed the YM2612. Active-display DMA bandwidth is limited to ~7.6 KB per frame.
- **Rule:** Restrict heavy DMA transfers to VBlank (max ~18 KB in NTSC). Split full-plane tilemap updates or palette reloads across multiple frames.

### ❌ Don't Treat Palette Color Index 0 as an Opaque Color
- **Symptom:** Background artwork shows through foreground sprites or tile planes unexpectedly.
- **Cause:** In Genesis VDP hardware, color index 0 of every palette row (PAL0..PAL3) is hardwired as transparent for sprites and tile planes.
- **Rule:** Reserve color index 0 strictly for transparency. Place solid background colors in indices 1..15.

### ❌ Don't Hand-Scale VGA 6-Bit DAC Colors by ×4
- **Symptom:** Blown-out, saturated, or distorted colors when porting DOS/PC graphics.
- **Cause:** Genesis uses 9-bit BGR (3 bits per RGB channel, values 0..7). Multiplying a 6-bit DAC value (0..63) by 4 treats it as 8-bit (0..255) and truncates the top bits incorrectly.
- **Rule:** Quantize colors properly: `vdp_channel = (vga_channel >> 3) & 0x7`. Let `rescomp` handle palette quantization when possible.

### ❌ Don't Write to CRAM Outside VBlank or HBlank (The CRAM Dot Artifact)
- **Symptom:** High-contrast single-pixel flashes, white dots, or horizontal speckling across the active display during palette fades or color cycling.
- **Cause:** Writing to Color RAM (CRAM) while the VDP electron beam is actively drawing a scanline causes internal bus contention with the VDP's digital-to-analog converter (DAC). The DAC latches transient bus data, rendering bright erroneous pixels on that raster line.
- **Rule:** Restrict all CRAM modifications to Vertical Blanking (`VBlank`) or strictly within the ~32 CPU cycle horizontal blanking window via Horizontal Interrupt (`H-INT`). Never write palettes asynchronously during active scanlines.

### ❌ Don't Assign Opaque Graphics to Sprite Palette 3 Colors 14 and 15 in S/H Mode
- **Symptom:** Sprite pixels appear transparent or create strange darkening/brightening holes over background planes instead of showing their assigned color.
- **Cause:** When Shadow and Highlight (S/H) mode is active (VDP register 12 bit 3 set), Sprite Palette 3 Colors 14 and 15 are hijacked by the VDP hardware as operator masks: Color 15 forces underlying pixels into Shadow (half brightness), and Color 14 forces underlying pixels into Highlight (double brightness).
- **Rule:** When using S/H mode, reserve Palette 3 indices 14 and 15 strictly for lighting masks (shadows, spotlights, lasers). Never assign standard foreground artwork to Palette 3 if it relies on colors 14 or 15.

### ❌ Don't Desynchronize Horizontal Scroll When Using 2-Cell Column VSRAM
- **Symptom:** Vertical strips of background tiles glitch, sheer jaggedly, or appear sliced in half vertically during diagonal camera movement.
- **Cause:** In 2-cell column vertical scroll mode (VDP register 11), VSRAM table offsets are mapped to fixed 16-pixel screen columns. If horizontal scrolling shifts the plane by a non-multiple of 16 pixels, the vertical scroll boundary no longer aligns with the tile boundary, cleaving 8×8 tiles down their middle.
- **Rule:** When using 2-cell column vertical scroll for wave/cylinder effects, keep horizontal scrolling locked, align horizontal panning to 16-pixel increments, or dynamically rotate VSRAM column offsets to match horizontal sub-tile displacement.

### ❌ Don't Exceed Sprite Scanline Limits (20 Sprites / 320 Pixels in H40)
- **Symptom:** Sprites flicker or disappear completely when characters, projectiles, and particle effects line up horizontally.
- **Cause:** The Genesis VDP line buffer has hard limits: max 20 sprites (16 in H32) and max 320 sprite pixels per scanline. When this budget is exhausted during scanline preparation, remaining sprites in the SAT linked list are dropped.
- **Rule:** Enforce an entity cap per horizontal band, assign higher visual priority to critical objects (player, bullets) in the SAT link list, and cycle lower-priority sprites across alternating frames (temporal multiplexing) when crowds assemble.

---

## 3. Sega 32X (Hitachi Dual SH-2 & Mars VDP) Antipatterns

### ❌ Don't Clear and Redraw the Entire Framebuffer Every Frame
- **Symptom:** Framerate collapses to 15–20 fps, and PWM audio emits a loud 60 Hz frame-buzz.
- **Cause:** The 32X framebuffer at `0x24000000` is uncached I/O memory. Writing 320×224 bytes (~72 KB) consumes immense bus bandwidth and locks out PWM FIFO refills.
- **Rule:**
  1. Only redraw dirty regions or moving entities.
  2. Maintain separate dirty rectangle lists per framebuffer: `s_dirty[2]` (because the 32X uses page flipping; a rectangle dirtied on frame $N$ remains dirty in the buffer displayed on frame $N+2$).
  3. Pre-render static HUDs and backdrops once into an offscreen SDRAM buffer and restore dirty rectangles.

### ❌ Don't Rely on Implicit Cache Coherency Between SH-2 Cores
- **Symptom:** Game works in fast/dynarec emulators (e.g. PicoDrive dynarec or `ares-harness --recompiler`) but locks up or displays corrupted geometry on real 32X hardware or pure-interpreter `ares`.
- **Cause:** Each SH-2 core has a private 4 KiB on-chip direct-mapped cache. SDRAM at `0x06000000` is cached. If Master SH-2 writes a command packet or mesh data to SDRAM, Slave SH-2 will read stale cache lines unless the memory is synchronized.
- **Rule:**
  - Route shared command blocks through **cache-through address space** (`0x26000000` for SDRAM, `0x20000000` for Mars registers / ROM).
  - Explicitly purge cache lines using `Mars_ClearCacheLine()` or `Mars_ClearCache()` when sharing data in cached SDRAM.

### ❌ Don't Poll COMM Registers with Unbounded Loops
- **Symptom:** Complete system freeze if one CPU experiences an interrupt or delay.
- **Cause:** `while (MARS_SYS_COMM4 != 0);` blocks indefinitely if the slave crashes or is stalled by audio/DMA.
- **Rule:** Always bound inter-CPU polling loops:
  ```c
  uint32_t timeout = 200000;
  while (MARS_SYS_COMM4 != 0 && --timeout);
  if (timeout == 0) { /* Fallback: recover, log error, or skip phase */ }
  ```

### ❌ Don't Overlap COMM Register Allocations
- **Symptom:** Doubled-image black screens, dropped inputs, or random crashes.
- **Cause:** Using `COMM4` for slave job dispatch while the boot firmware or 68000 uses `COMM4` for the `S_OK` handshake causes race conditions that corrupt Mars registers.
- **Rule:** Maintain a strict, explicit COMM register map:
  - `COMM0` / `COMM2`: Controller input polling & telemetry.
  - `COMM4`: Boot handshake (`M_OK` / `S_OK`).
  - `COMM6`: Slave core heartbeat / liveness counter.
  - `COMM8`..`COMM14`: Application job commands, parameters, and return codes.

### ❌ Don't Assume `long` is 64-Bit on SH-2
- **Symptom:** Distance calculations, hit detection, or AI logic pass on host tests but fail on 32X.
- **Cause:** On SH-2 GCC, `sizeof(int) == 4` and `sizeof(long) == 4`. Distance-squared operations (`dx*dx + dy*dy`) in 16.16 fixed point easily overflow 32 bits.
- **Rule:** Use `int64_t` or `long long` for distance-squared and high-precision intermediate accumulators.

### ❌ Don't Execute Runtime Divides in Hot Pixel/Vertex Loops
- **Symptom:** Frame time spikes dramatically on 3D projections or raycasting.
- **Cause:** The SH-2 lacks a single-cycle hardware divide instruction. 32-bit integer division takes 30–40 cycles, and 64-bit division calls `__divdi3` in libgcc.
- **Rule:**
  - Replace division by powers of 2 with shifts (`>>`).
  - Replace projection division `screen_x = (world_x * focal) / z` with precomputed reciprocal tables:
    ```c
    screen_x = (world_x * focal * recip_table[z >> 12]) >> (RECIP_SH + 12);
    ```

### ❌ Don't Prematurely Clear COMM0 Before Sending Final Word ACK in 32X SRAM Handshakes
- **Symptom:** Battery SRAM save or load operations consistently time out or hang on the very last word; save files appear truncated or corrupt on reset.
- **Cause:** In the 68000 resident save handler (`sram_save` / `sram_load`), branching to the finish label upon writing/reading the last word and setting `MARS_COMM0 = 0x0000` *before* transmitting the final `0x8000 | words` acknowledgment deprives the Master SH-2 of the completion signal it is actively waiting for.
- **Rule:** The 68000 must:
  1. Disable `SRAM_CTRL = 0x00` immediately after accessing the final SRAM byte (restoring cartridge ROM mapping without delay).
  2. Emit the final word ACK: `MARS_COMM0 = 0x8000 | d4`.
  3. Wait with a timeout for the Master SH-2 to acknowledge receipt by clearing `COMM0 == 0`.

### ❌ Don't Map Cartridge SRAM While Slave SH-2 Reads Cartridge ROM (The Audio Screech / Freeze Trap)
- **Symptom:** Loud audio screeching, digital buzzing, voice sample corruption, or sudden 32X lockups during game saving or loading.
- **Cause:** Asserting battery SRAM (`SRAM_CTRL = 1` at `0xA130F1` on the 68000) maps the SRAM aperture at `0x200000..0x203FFF` on the 68000 bus, which directly overlays the Cartridge ROM window (`0x02200000..0x023FFFFF`) on the SH-2 bus. If the Slave SH-2 is actively streaming PWM sound samples, ADPCM voice lines, or assets from ROM while SRAM is asserted, the SH-2 reads garbage data instead of audio bytes, resulting in harsh acoustic distortion or bus deadlocks.
- **Rule:** Always enforce inter-core ROM read pausing before touching SRAM:
  1. Master SH-2 signals Slave SH-2 via `COMM4 = 0xFF01` (ROM pause request).
  2. Slave SH-2 acknowledges with `COMM4 = 0xFF02`, ceases all ROM reads, and outputs neutral silence (e.g. sample midpoint `1043` to `MARS_PWM_MONO`) while waiting.
  3. Master SH-2 requests 68000 to assert `SRAM_CTRL` and complete the transfer.
  4. 68000 clears `SRAM_CTRL = 0` immediately upon the last word access.
  5. Master SH-2 signals Slave SH-2 to resume normal ROM streaming (`COMM4 = 0`).

### ❌ Don't Switch SSF Bank Slot 0 (The SRAM_CTRL Clobber Trap)
- **Symptom:** Battery-backed saves vanish on hardware, SRAM fails to enable, or cartridge mapping behaves erratically after bank switches.
- **Cause:** In the Sega SSF 32 MiB cartridge mapper, register `0xA130F1` corresponds to Bank Slot 0 (`0x000000..0x07FFFF`), but `0xA130F1` bit 0 is simultaneously the Genesis hardware `SRAM_CTRL` register. Writing a bank number to slot 0 clobbers `SRAM_CTRL`, either locking out SRAM permanently or accidentally enabling SRAM over the boot ROM.
- **Rule:** Slot 0 must remain permanently locked. Both the 68000 `bank_switch` assembly routine and the SH-2 `Mars_SetBankPage` C API must guard against slot 0:
  ```m68k
  bank_switch:
          andi.w  #0x0007, d0             | d0 = slot 0..7
          beq.w   1f                      | slot 0 (0xA130F1) is SRAM_CTRL; never bank-switch!
          add.w   d0, d0
          lea     0xA130F1, a0
          move.b  d1, (a0, d0.w)
  1:      move.w  #0, MARS_COMM0
          rts
  ```
  ```c
  void Mars_SetBankPage(uint8_t slot, uint8_t page) {
      if ((slot & 7) == 0) return; /* Slot 0 is SRAM_CTRL; never switch! */
      ...
  }
  ```

### ❌ Don't Omit SH-2 Cache Invalidation After SSF Bank Switching
- **Symptom:** After bank switching, the 32X continues executing old code or reading old asset tiles, or crashes with an Illegal Instruction.
- **Cause:** While the 68000 switches the physical ROM bank mapped into the SH-2 address window, the SH-2 on-chip 4 KiB direct-mapped cache still contains cached cache-lines from the previous bank. Any instruction fetch or cached operand read returns stale data.
- **Rule:** After the 68000 completes the bank switch and clears `COMM0`, the SH-2 must purge its internal cache by writing `0x11` (CP=1 Cache Purge, CE=1 Cache Enable) to the Cache Control Register (`CCR` at `0xFFFFFE92`):
  ```c
  /* Purge SH-2 cache so cached reads from old bank are evicted */
  *(volatile uint8_t *)0xFFFFFE92 = 0x11;
  ```

### ❌ Don't Leave Lingering Handshake Signatures in COMM Registers After Boot
- **Symptom:** Audio effects fire spontaneously upon boot, spurious sound channels hang, or slave jobs launch with corrupted opcodes.
- **Cause:** Boot firmware and crt0 routines exchange handshake markers (such as `0x4433`, `0x4D32`, `M_OK`, `S_OK`) across `COMM0..COMM4`. If the main game loop begins polling `COMM4` for audio triggers without explicitly clearing these registers first, the lingering boot marker is misread as a sound effect ID or job command.
- **Rule:** Both Master and Slave SH-2 must explicitly clear `COMM0` and `COMM4` to `0` immediately after completing their boot synchronizations. Furthermore, Slave SH-2 must clear `COMM4 = 0` as soon as it consumes an audio trigger command.

### ❌ Don't Overwrite Command Parameter COMM Registers with Free-Running Telemetry
- **Symptom:** Intermittent, catastrophic corruption of SRAM save slots, bank switches pointing to random pages, or dropped player input.
- **Cause:** Writing per-frame telemetry (such as `MARS_SYS_COMM2 = tickcount`) in the main rendering loop overwrites `COMM2` while `COMM2` is simultaneously being used as the word count argument for an `sram_load` operation or page argument for `bank_switch`.
- **Rule:** Maintain absolute separation between telemetry registers and command parameter registers. Never write free-running telemetry into registers shared with multi-word command handshakes, or halt telemetry writes while commands are in flight.

### ❌ Don't Identify SSF Banked Cartridges with "SEGA 32X" in the Cartridge Header
- **Symptom:** Emulators (`ares`, PicoDrive WASM) and flash cartridges (Mega EverDrive Pro / MegaSD) treat the ROM as a flat 4 MiB cartridge. Writes to `0xA130F1..0xA130FF` are ignored, and bank-switched assets beyond 4 MiB read as mirrors of the first 4 MiB.
- **Cause:** Emulators and flashcart mappers key off the 16-byte console identifier at ROM offset `0x100`. Standard 32X games use `"SEGA 32X        "`, whereas SSF banked games require `"SEGA SSF        "`.
- **Rule:** When the ROM exceeds 4 MiB and uses the SSF mapper, set the cartridge header console field at `0x100` explicitly to:
  ```m68k
  .ascii  "SEGA SSF        "
  ```

### ❌ Don't Thrash SSF Bank Slots by Switching the Same Slot Mid-Render
- **Symptom:** Severe framerate drops, 68000 `COMM0` timeout warnings, or objects rendering with incorrect palette/graphic data mid-scene.
- **Cause:** Switching the same 512 KiB SSF slot (e.g. Slot 7) back and forth between two asset packs (e.g., interactive objects `'D32O'` and ground loot items `'D32I'`) during the active rasterization pass serializes SH-2 execution behind 68000 bank switch handshakes.
- **Rule:** Pin frequently accessed asset categories to dedicated SSF slots across the entire frame (e.g., Slot 6 permanently mapped to `0x02300000` for objects, Slot 7 mapped to `0x02380000` for items). If a slot must be borrowed, restore the primary level theme page immediately before floor and wall passes.

### ❌ Don't Anchor Camera to Extrapolated Simulation Positions on 60 Hz Display Loops
- **Symptom:** 5-pixel camera lag wobble, jittery scrolling, or player sprites visibly overshooting through solid dungeon walls before snapping back.
- **Cause:** Extrapolating positions beyond the latest fixed simulation tick (e.g., with Catmull-Rom splines or velocity addition) overshoots during frame drops or direction changes. Furthermore, smoothing camera motion independently from the player sprite creates phase lag.
- **Rule:**
  1. Always step the fixed simulation (`d32_tick_step`) *before* computing the sub-tick interpolation fraction (`tick_frac`).
  2. Reset the tick accumulator upon unpausing or exiting menus to prevent burst simulations.
  3. Use monotonic linear interpolation (`actor_lerp_pos_fp`) clamped strictly within `[prev, current]`.
  4. Anchor the player sprite directly to screen-space center while locking camera coordinates to `target_fp` to eliminate camera lag wobble completely.

### ❌ Don't Use Symmetric Radial Culling on Isometric Displays with Tall Vertical Architecture
- **Symptom:** Tall building roofs, cathedral spires, or multi-tier dungeon walls pop out of existence or flicker while the player is standing south of them, even though the roof should clearly extend into the visible viewport.
- **Cause:** Flat isometric floor diamonds have zero vertical height and cull tightly against screen bounds ($dcx + dcy \le 16$). However, tall multi-tier wall pieces (e.g. 7 tiers = 112 pixels tall) cast their tops northwestward and upward onto the screen from base tiles situated far south ($dcx + dcy > 16$). Standard symmetric culling discards the base tile, erroneously culling the visible roof.
- **Rule:** Use asymmetric visibility culling envelopes with an extended southern visibility boundary:
  ```c
  #define VIS_FLOOR   16  /* Base floor tile culling radius */
  #define VIS_WALL_S  28  /* Extended southern culling radius for tall roofs/walls */

  bool is_visible = (dcx + dcy <= VIS_FLOOR) || 
                    (dcx + dcy <= VIS_WALL_S && piece_has_tall_roof);
  ```

### ❌ Don't Spin Tightly on Uncached `COMM` or `FBCTL` Registers
- **Symptom:** Frame times balloon by 2–10× or handshake waits exceed 1 second on physical 32X hardware even though `ares` and PicoDrive show negligible overhead.
- **Cause:** Tight uncached polling of `MARS_SYS_COMM*` (`0x20004020..`) or `MARS_VDP_FBCTL` hammers the shared 23 MHz external bus, starving the peer SH-2, VDP FIFO, and PWM audio.
- **Rule:** Insert an L1-cached register-only backoff loop (`sh2_bus_relax(16..64)` using `dt`/`bf`) between uncached register reads (see `references/real-hardware-vs-emulators.md`).

### ❌ Don't Bulk-Read VDP DRAM (`0x24000000`) Per Frame
- **Symptom:** A mirror, post-process, or read-modify-write VDP copy costs ~10–20 ms/frame on real hardware while looking almost free in emulators.
- **Cause:** Writes buffer through the 32X VDP's 4-word write FIFO, whereas VDP DRAM reads bypass the FIFO and stall against VDP scanout and DRAM refresh (~4–8× slower than writes).
- **Rule:** Track dirty `16x16` screen cells in SDRAM (`SCROLL` ring / dirty lists) and copy only changed 4-byte-aligned horizontal spans via longword `mov.l` bursts (`sh2_copy_rect4`).

### ❌ Don't Inline Heavy Audio Mixing Inside the 22 kHz PWM ISR
- **Symptom:** Enabling sound/music causes the Slave SH-2's non-audio workload to slow down by ~5–9× on physical hardware while emulators miss the penalty.
- **Cause:** Inlining multi-voice ADPCM/SFX mixing pushes the 22 kHz ISR past ~2 KiB with heavy callee-saved spills, evicting half of the Slave SH-2's 4 KiB L1 I-cache on every interrupt.
- **Rule:** Make PWM ISR entry a tiny leaf fast-path (`< 256 B`) that handles idle DC midpoint feeding inline and tail-calls an `__attribute__((noinline))` slow mixer only when voices or music are active.

### ❌ Don't Split One Viewport's Uncached 16-Bit ROM RLE Across Both SH-2s
- **Symptom:** Dual-SH2 Y-band RLE rendering measures faster in PicoDrive and neutral in `ares`, yet runs *slower* than serial Master on physical 32X silicon.
- **Cause:** Both CPUs contend simultaneously on uncached Cartridge ROM wait states, the 4-word VDP write FIFO, and byte-aligned VDP stalls.
- **Rule:** Parallelize SDRAM-resident `mov.l` strips (walls, terrain, transformed slabs) or completely disjoint split-screen viewports with independent cache lines, and keep shared uncached RLE serial or bank-coalesced.

### ❌ Don't Leave `SR.I = 0` or Touch Cartridge ROM During `CCR` Purge / `RV = 1`
- **Symptom:** Code runs cleanly in `ares` / PicoDrive but immediately freezes on physical hardware (often stuck in Vector 64 or random bus lockups during SSF bank swaps / EDIO transfers).
- **Cause:** Real 32X Gate Array idle `~IRL0` asserts `IRL = 1` (`Vector 64`) whenever `SR.I < 2`, purging `0xFFFFFE92` from cached space executes stale instructions across `CE = 0`, and 68000 `RV = 1` (`0xA15107`) blocks every SH-2 ROM fetch including `VBR` exception vectors.
- **Rule:** Set `SR.I` strictly just below your lowest active IRQ (`0x50` Slave PWM, `0x90` Master H/V-INT), install per-vector `SEC_ERR_VEC` fault capture, purge `CCR` strictly from uncached `0x22xxxxxx` with `SR.I = 15`, and keep both SH-2s executing inside SDRAM `.data` (`0x06xxxxxx`) with IRQs masked whenever `RV = 1` is active.

### ❌ Don't Thrash SSF Banks Mid-Frame or Use `Overwrite16` on Sparse Tiles
- **Symptom:** Dense levels drop frames from repeated `Mars_SetBankPage()` stalls and sparse sprites still saturate VDP bandwidth despite using VDP Overwrite Image (`0x24020000`).
- **Cause:** Each `Mars_SetBankPage()` parks Slave in SDRAM, toggles `RV = 1`, and purges SH-2 L1 caches; meanwhile `0x00` bytes written to Overwrite Image still consume 4-word VDP FIFO slots even when transparent.
- **Rule:** Pin active biome data in Slot 6, manage Slots 5 + 7 as a 2-way LRU with dependency-preserving bank-coalesced draw scheduling, and gate `Overwrite16` strictly to dense sprites (`>= 62.5%` opaque pixels, e.g. `opaque >= h_trim * 10` per 16 px width).

---

## 4. Sega CD / Mega-CD Architecture Antipatterns

### ❌ Don't Access Word RAM Without Verifying Mode & Priority
- **Symptom:** Bus stalls, graphical tearing, or system lockups.
- **Cause:** In 2M mode, the entire 256 KiB Word RAM belongs to either the Main-CPU or Sub-CPU. Accessing Word RAM when the other CPU holds bus priority locks the requesting CPU.
- **Rule:** Always poll the `RET` / `DMNA` control flags in the communication registers before accessing Word RAM. In 1M mode, alternate banks cleanly between display and rendering.

### ❌ Don't Execute Sub-CPU Code from Word RAM During Bank Swapping
- **Symptom:** Sub-CPU crashes into unmapped memory or executes garbage instructions.
- **Cause:** Toggling Word RAM bank ownership while executing code residing in that bank unmaps the running program.
- **Rule:** Run all Sub-CPU drivers, interrupt handlers, and communication loops from **Program RAM (512 KiB)**. Use Word RAM strictly for graphics stamping, framebuffers, and streaming buffers.

### ❌ Don't Stream Uncompressed CD-DA Without Buffering for Seek Latency
- **Symptom:** Game freezes or audio drops out during level transitions or track loops.
- **Cause:** The Sega CD 1× drive has seek times up to 800 ms. Calling BIOS CD-DA play commands mid-game halts or lags audio playback if the laser head must reposition.
- **Rule:** Pre-seek CD tracks during non-interactive loading screens or mask track transitions with Ricoh PCM ambient cues.

---

## 5. Audio (YM2612, PSG, PWM, & XGM) Antipatterns

### ❌ Don't Emit YM2612 Key-Off and Key-On at the Exact Same Timestamp
- **Symptom:** Notes randomly fail to play or go completely silent.
- **Cause:** The YM2612 hardware envelope generator requires a release phase before re-triggering. Emitting key-off and key-on at identical timestamps prevents the envelope generator from seeing the transition.
- **Rule:** Always insert a minimum **1.5 ms gap** (`KEY_GAP_S`) between key-off and key-on in VGM logs or sound drivers.

### ❌ Don't Touch YM2612 Register `0x2B` After Enabling DAC
- **Symptom:** Drum tracks and sampled sound effects vanish completely on real hardware.
- **Cause:** Register `0x2B` enables/disables the DAC on FM Channel 6 (`0x80` = DAC enable, `0x00` = normal FM). Global initialization sequences that overwrite `0x2B` after DAC startup disable the DAC output.
- **Rule:** Reserve FM Channel 6 exclusively for DAC audio when sampled percussion is present. Do not emit register `0x2B = 0x00` writes in track data.

### ❌ Don't Starve the 32X PWM Audio FIFO
- **Symptom:** PWM audio degrades into a buzzing, harsh 60 Hz hum.
- **Cause:** The hardware PWM FIFO holds only a small number of samples (4–8 words). If the CPU rendering thread delays sample pushes past the FIFO drain rate, the FIFO underruns.
- **Rule:**
  - Dedicate the **Slave SH-2** exclusively to audio mixing and FIFO feeding.
  - Mix at a robust, sustainable rate (e.g., 11,025 Hz or 22,050 Hz).
  - Use timer interrupts or DMA streaming rather than unbounded main-loop polling.

### ❌ Don't Route Bass Frequencies to the SN76489 PSG
- **Symptom:** Bass notes play out of tune or produce gross ~890-cent pitch errors.
- **Cause:** The PSG tone generator frequency divider bottoms out around ~C2 (~65 Hz). It cannot produce notes below this frequency without pitch clamping.
- **Rule:** Always route bass and sub-bass parts to YM2612 FM channels. Only route high melody, arpeggios, and noise effects to PSG.

---

## 6. Testing & Emulation Antipatterns

### ❌ Don't Assume "Compiles Cleanly" Means "Boots"
- **Symptom:** A clean build produces `rom.bin`, but running it yields an immediate black screen.
- **Cause:** Missing palette initialization, unhandled VBlank interrupts, infinite wait loops, or stripped entry points (`--gc-sections`).
- **Rule:** Always enforce a two-tier verification gate:
  1. Tier 1: Host logic oracle (fast logic assertion).
  2. Tier 2: Headless emulator (`ares-harness`, pure SH-2 interpreter) asserting non-black, colourful, changing frames.

### ❌ Don't Inject Controller Inputs on Frame 0
- **Symptom:** Automated tests report menu transitions or start buttons failing to work.
- **Cause:** Real hardware and accurate emulators require 20–30 frames to complete power-on reset, initialize VDP registers, and clear memory before accepting gamepad inputs.
- **Rule:** Always run an initial idle period (`run 30`, or `run 120` for banked 32X ROMs) before injecting scripted joypad inputs.

### ❌ Don't Equate Emulated Frames to Game Logic Iterations
- **Symptom:** Automated tests capture blank screens because enemies or events have not spawned.
- **Cause:** Under heavy rendering workloads, a game running at 20 fps advances its simulation once every 3 emulated frames. Scripting `run 60` advances the game logic by only 20 ticks.
- **Rule:** Calibrate test timeouts against internal simulation ticks or use explicit state markers rather than fixed emulated frame counts.

### ❌ Don't Use PicoDrive WASM's `sh2.poll_cycles` as an Accumulating Idle Counter in Wasm
- **Symptom:** WebAssembly emulator telemetry displays permanently pinned values (e.g. `Master SH-2 = 100%`, `Slave SH-2 = 5%`) regardless of true CPU workload, or CPU load counters report wildly fluctuating negative/overflow values.
- **Cause:** In PicoDrive (`pico/32x/memory.c`), `sh2.poll_cycles` is NOT an accumulating cycle counter. It is set to `sh2_cycles_done_t(sh2)` (the core's cycle timestamp) when the SH-2 enters polling mode (`CPOLL|VPOLL|RPOLL`), and is reset to `0` whenever polling exits. Subtracting `msh2.poll_cycles - s_last_poll` across frames computes meaningless differences between absolute timestamps and 0.
- **Rule:** Do not attempt to calculate SH-2 idle percentages from `sh2.poll_cycles` in frontend harnesses. Instead, have the SH-2 firmware measure its own active cycle execution or stack waterline via an in-ROM profiler (`profile.c`), and publish real telemetry via `COMM12` (`(msh2_load << 8) | ssh2_load`) or the Z80 mailbox (`0x0105`).

### ❌ Don't Trust Emulator Frame Timings, WDT Ratios, or Even-Frame Sampling for Real 32X Profiling
- **Symptom:** A scene holds 30–60 FPS in PicoDrive and `ares-harness` (even in pure SH-2 interpreter mode), or live profiling reports half the true frame cost / clean `178 us` ticks that don't sum to 60 Hz VBlank on real hardware.
- **Cause:** Emulators ignore external SH-2 bus contention, VDP DRAM read wait-states, and L1 cache eviction penalties; `WTCSR = 0xA527` (`CKS = 7`) on real SH7604 silicon ticks at **`phi/8192`** (`356 us/tick` @ 23.01 MHz), not `phi/4096`; and sampling every even VBlank (`div = 2, 4, 6`) in alternating-viewport renderers aliases onto only `FB0` or `FB1`.
- **Rule:** Keep `ares` as the deterministic correctness gate, verify performance exclusively with hardware telemetry (`medpro_bridge`) using `SH2_WDT_SHIFT = 13` (`356 us/tick`) calibrated against VBlank, and sample with `div = 1` or odd divisors (`div = 5`). See `references/real-hardware-vs-emulators.md`.

---

### ❌ Don't Call Software Floating-Point (`float`, `double`, `math.h`) in Frame Loops
- **Symptom:** Unexplained, catastrophic framerate collapse from 60 fps to 10–15 fps upon adding physics, 3D math, or particle routines.
- **Cause:** Neither Motorola 68000, Z80, nor Hitachi SH-2 possess a hardware Floating-Point Unit (FPU). Any floating-point operation emits software emulation library calls (`__addsf3`, `__mulsf3`, `__divsf3`) taking 80 to 5,000 clock cycles per operation.
- **Rule:** Always use **Q16.16 fixed-point math** (`fix16_t` from `assets/fixmath/`) or Q8.8. On SH-2, use the hardware-accelerated 4-cycle `dmuls.l` + `xtrct` multiplier sequence (`fix16_fast_mul_sh2`).

### ❌ Don't Allocate Multi-Kilobyte Trigonometry LUTs in Console Working RAM
- **Symptom:** Stack overflow or `.bss` section collision on Genesis (64 KiB Work RAM) or 32X (256 KiB SDRAM).
- **Cause:** Porting desktop math libraries that allocate large static cache tables (e.g., 4096-entry 32-bit sin/atan caches = 16–32 KiB of RAM), consuming 25–50% of total available console RAM.
- **Rule:** Use zero-RAM polynomial parabolic approximations (`fix16_sin`, `fix16_atan2` in `assets/fixmath/fix16_trig.c`). They consume 0 bytes of RAM and calculate in ~16 CPU cycles with < 0.05% error.

### ❌ Don't Ignore Q16.16 Fixed-Point Overflow in Distance/Dot-Product Calculations
- **Symptom:** Camera jumps, world wrapping, or entities snapping to screen bounds when moving far from the origin.
- **Cause:** In signed Q16.16, the maximum representable integer is $32,767$. Squaring a coordinate distance $> 181$ ($181^2 = 32,761$) overflows a 32-bit integer before the result can be shifted.
- **Rule:** Use saturating math (`fix16_smul`, `fix16_sadd`), pre-scale coordinates before computing vector lengths ($(\Delta x / 2)^2 + (\Delta y / 2)^2$), or compute dot products using 64-bit accumulators.

### ❌ Don't Perform Runtime 32-bit Integer Division in Inner Raster Loops
- **Symptom:** Software 3D polygon rasterizers, perspective projection, or voxel columns crawl at single-digit framerates.
- **Cause:** Neither 68000 nor SH-2 has a single-cycle 32-bit hardware divider (SH-2 requires 32 sequential 1-cycle `div1` step instructions).
- **Rule:** Hoist divisions out of raster loops, replace divisions with multiplication by pre-computed reciprocal lookup tables (`RECIP_SH`), or use binary restoring division.

