# Target Console Integration (`edio_wire` + EDIO Drivers)

This directory contains lightweight, MIT-licensed target drivers and reference snippets for wiring your Genesis, Sega CD, or Sega 32X game to `medpro_bridge`.

## 1. Sega Genesis / Mega Drive / Sega CD (Direct 68000)

Copy [`../edio_wire.h`](../edio_wire.h), [`../edio_wire.c`](../edio_wire.c), and [`edio_genesis_example.c`](edio_genesis_example.c) into your SGDK or bare-metal 68000 project:

1. Call `edio_gen_probe()` once at startup. It performs a zero-write read probe against `EDIO_REG_SYSSTAT` (`0xA130D4`), returning `0` immediately on emulators (`ares`, PicoDrive) or non-PRO cartridges.
2. Call `edio_gen_frame_service(fps, scene_id, m68k_pct, pad1)` once per frame to refresh `EDIO->MBX`, drain inbound `"SEGC"` commands from `0xA130D1`, and emit 68-byte `"SEGT"` telemetry frames over USB (`CMD_USB_WR`).
3. You can also stream plain-text debug lines via `edio_gen_log("entered stage 2\n")`; `medpro_bridge` demultiplexes newline-terminated ASCII logs from binary frames automatically and publishes them to SSE `event: log` and OSC `<prefix>/log`.

## 2. Sega 32X (`RV=1` WRAM Trampoline + SH-2 Profiler Bridge)

On real 32X hardware (`ADEN=1`), Genesis 68000 writes to cartridge space (`0xA130D0..DF`) fail unless bit 0 (`RV`) of `MARS_DREQ_CTL_LO` (`0xA15107`) is set to `1`. Setting `RV=1` simultaneously unmaps `0x880000` ROM for the 68000 and stalls SH-2 cartridge fetches, so follow these rules:

1. **Execute from 68000 WRAM (`0xFF0000+`)**: Copy [`edio_32x_wram.s`](edio_32x_wram.s) into 68000 WRAM at boot (alongside your SSF2/EEPROM bank switch trampoline) and call the WRAM copy.
2. **Park Both SH-2s in SDRAM during `COMM0` EDIO bursts**: Before asking the 68000 (via `COMM0`/`COMM2`) to run `edio_wram_probe`, `edio_wram_poll_rx`, or `edio_wram_usb_tx`, park Slave SH-2 in SDRAM (with PWM/ROM fetches paused) and disable interrupts (`SR.I = 15`) on Master SH-2 so no cached/uncached ROM fetch collides with `RV=1`.
3. **Never write `CMD_MEM_RD`/`WR` to PSRAM (`< 0x01000000`) while running**: Keep runtime inspection confined to `EDIO->MBX` (`0x01800300`), `EDIO->FIFO` (`0x01810000`), unused 512 KiB SRAM (`0x01000000`), or SH-2-served `MEDPRO_OP_PEEK_MEM` requests via `"SEGM"`.

## 3. Bridging from [`assets/profile/profile.h`](../../profile/profile.h)

Populate `MedProTelem` directly from `D32ProfileTelemetry` inside your SH-2 post-flip frame hook:

```c
MedProTelem t;
memset(&t, 0, sizeof(t));
t.version              = MEDPRO_WIRE_VER;
t.platform             = MEDPRO_PLAT_32X;
t.seq                  = frame_seq++;
t.fps                  = (uint8_t)prof->fps;
t.frame_time_ms        = prof->frame_time_ms;
t.master_sh2_pct       = prof->master_sh2_load_pct;
t.slave_sh2_pct        = prof->slave_sh2_load_pct;
t.m68k_pct             = prof->m68k_load_pct;
t.z80_pct              = prof->z80_load_pct;
t.sim_us               = prof->sim_time_us;
t.render_us            = prof->render_time_us;
t.audio_us             = prof->slave_mix_time_us;
t.vblank_wait_us       = prof->vblank_wait_us;
t.bank_swaps_per_sec   = prof->bank_swaps_per_sec;
t.ram_free_256b        = (uint8_t)(prof->sdram_free >> 8);
t.stack_watermark_256b = (uint8_t)((prof->stack_watermark + 255u) >> 8);
```
