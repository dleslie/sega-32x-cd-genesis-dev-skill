# Mega EverDrive PRO Network Bridge (`medpro_bridge`)

Zero-dependency portable C11 daemon (`medpro_bridge`) exposing Mega EverDrive PRO/CORE USB connectivity (`krikzz/edlink` & `krikzz/mega-ed-pub` protocol) over your LAN from any Linux/macOS host or SBC (Raspberry Pi, Orange Pi, etc.):

- **Live Multi-CPU Profiling & Remote Debugging**: Streams 68-byte `'SEGT'` telemetry frames (`MedProTelem`) over USB CDC (`CMD_USB_WR`), interleaves plain-text debug log lines, polls `EDIO->MBX` (`0x01800300`) and voltage/battery rails (`CMD_GET_VDC`), supports live memory peeking (`MEDPRO_OP_PEEK_MEM` -> `'SEGM'`), remote scene/flag toggles, 16-bit parameter pokes, custom user opcodes (`0x80..0xFF`), and virtual controller injection (`MEDPRO_OP_VPAD`).
- **Remote ROM Flashing & Fast Code Patching**: Full ROM upload (`usb-games/<name>`, up to 16 MiB) + reset-to-menu (`HOST_RST_HARD` pin B2 for 32X, `HOST_RST_SOFT` for Genesis) + `'*i'`/`'*s'` boot (`POST /api/flash`), plus fast code-only Page-0 patching (`<= 512 KiB`) via `CMD_F_FPTR(0)` (`POST /api/patch-code`) leaving upper SSF asset pages intact on MicroSD.
- **Network Interfaces**:
  - **HTTP/1.1 REST + SSE + Live Web Dashboard**: `GET /`, `/api/status`, `/api/telem`, `/api/events`, `/api/mbx`, `/api/mem`, `/api/cmd`, `/api/reset`, `/api/flash`, `/api/patch-code` (`:8080`)
  - **Bidirectional OSC 1.0 over UDP**: `:9000` (`<prefix>/subscribe`, `<prefix>/profile/*`, `<prefix>/hw/*`, `<prefix>/mem/peek`, `<prefix>/log`, `<prefix>/cmd/*`, default `--osc-prefix /sega`)
  - **Zero-Conf LAN Discovery**: RFC 6762/6763 mDNS/DNS-SD (`_sega-medpro._tcp.local.` & `_osc._udp.local.`) + UDP beacon `"SEGA_MEDPRO_DISCOVER"` (`:32032`)

## Build, Test & Run

```bash
# Build native daemon & run full unit + --mock smoke suite
make
make test

# Cross-compile for an ARM64 Raspberry Pi / SBC
make CC=aarch64-linux-gnu-gcc

# Run without attached console hardware using the built-in simulator
./build/medpro_bridge --mock --http-port 8080 --osc-port 9000

# Run with custom game branding & OSC namespace
./build/medpro_bridge --osc-prefix /mygame --service-type _mygame._tcp \
    --title "My Sega Game // Live Profiler" --token secret123
```

## SBC Systemd & Udev Setup

```bash
sudo cp deploy/99-everdrive-pro.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo cp build/medpro_bridge /usr/local/bin/
sudo cp deploy/medpro-bridge.service /etc/systemd/system/
sudo systemctl enable --now medpro-bridge
```

## Console Target Integration

See [target/README.md](target/README.md), [edio_wire.h](edio_wire.h), [target/edio_genesis_example.c](target/edio_genesis_example.c), and [target/edio_32x_wram.s](target/edio_32x_wram.s) for drop-in Genesis 68000 and Sega 32X `RV=1` WRAM drivers.
