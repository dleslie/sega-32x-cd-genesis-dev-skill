// SPDX-License-Identifier: MIT

/**
 * @file edlink_proto.h
 * @brief Native POSIX C11 USB CDC driver and mock simulator for Mega EverDrive PRO/CORE.
 *
 * Implements Krikzz's Mega EverDrive USB link protocol (`krikzz/edlink` & `krikzz/mega-ed-pub`)
 * without Mono/.NET dependencies, plus an in-process `--mock` target for CI and development
 * without attached console hardware.
 */

#ifndef MEDPRO_EDLINK_PROTO_H
#define MEDPRO_EDLINK_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include "edio_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ED_STATUS_KEY         0x5Au
#define ED_STATUS_KEY_OLD     0xA5u
#define ED_PROTOCOL_MEGA      0x05u
#define ED_DEV_MEGA_PRO       0x18u
#define ED_DEV_MEGA_CORE      0x25u

/* FCI internal cartridge bus address map (krikzz/mega-ed-pub) */
#define ED_ADDR_ROM           0x00000000u
#define ED_ADDR_SRAM          0x01000000u
#define ED_ADDR_BRAM          0x01080000u
#define ED_ADDR_CFG           0x01800000u
#define ED_ADDR_MBX           0x01800300u
#define ED_ADDR_FIFO          0x01810000u

/* EDIO USB commands matching krikzz/edlink */
#define ED_CMD_STATUS         0x10u
#define ED_CMD_GET_VDC        0x13u
#define ED_CMD_MEM_RD         0x19u
#define ED_CMD_MEM_WR         0x1Au
#define ED_CMD_FPG_USB        0x1Eu
#define ED_CMD_USB_WR         0x22u
#define ED_CMD_SYS_INF        0x26u
#define ED_CMD_HOST_RST       0x29u
#define ED_CMD_STATUS2        0x40u
#define ED_CMD_F_FOPN         0xC9u
#define ED_CMD_F_FRD          0xCAu
#define ED_CMD_F_FWR          0xCCu
#define ED_CMD_F_FCLOSE       0xCEu
#define ED_CMD_F_FPTR         0xCFu
#define ED_CMD_F_FINFO        0xD0u
#define ED_CMD_F_DIR_MK       0xD2u
#define ED_CMD_F_DEL          0xD3u
#define ED_CMD_F_AVB          0xD5u

#define ED_FA_READ            0x01u
#define ED_FA_WRITE           0x02u
#define ED_FA_CREATE_ALWAYS   0x08u
#define ED_FA_MAKEPATH        0x80u

#define ED_HOST_RST_OFF       0u
#define ED_HOST_RST_SOFT      1u
#define ED_HOST_RST_HARD      2u

typedef enum {
    ED_TRANSPORT_NONE = 0,
    ED_TRANSPORT_SERIAL,
    ED_TRANSPORT_FDPAIR,
    ED_TRANSPORT_MOCK
} EdTransportKind;

typedef struct {
    uint32_t serial_g;
    uint32_t serial_l;
    uint32_t boot_ctr;
    uint32_t game_ctr;
    uint16_t sw_ver;
    uint16_t hw_ver;
    uint16_t boot_ver;
    uint8_t  device_id;
    uint32_t flash_size;
} EdSysInfo;

typedef struct {
    uint16_t v50_mv;
    uint16_t v25_mv;
    uint16_t v12_mv;
    uint16_t bat_mv;
} EdVdcInfo;

typedef struct {
    int        active;
    uint8_t    rx_ring[8192];
    size_t     rx_head;
    size_t     rx_tail;
    uint16_t   mbx_word;
    uint8_t    sram[4096];
    uint8_t    last_rom_head[128];
    uint32_t   last_rom_size;
    char       last_rom_name[128];
    uint8_t    in_menu;
    uint8_t    rst_state;
    uint32_t   tick_ctr;
    uint16_t   seq;
    uint8_t    platform;
    uint8_t    scene_id;
    uint8_t    sub_id;
    uint8_t    stream_on;
    uint8_t    stream_div;
    uint16_t   flags;
    uint16_t   user[6];
    uint16_t   vpad_mask[2];
    uint8_t    vpad_ttl[2];
    uint32_t   boot_ctr;
    uint32_t   game_ctr;
} EdMockState;

typedef struct {
    EdTransportKind kind;
    int             rd_fd;
    int             wr_fd;
    uint32_t        baud_rate;
    char            port_path[128];
    int             connected;
    int             in_menu_or_reset;
    uint8_t         protocol_gen;
    uint8_t         protocol_id;
    uint8_t         device_id;
    uint8_t         rst_state;
    char            last_err[256];
    EdMockState     mock;
} EdLink;

typedef void (*EdProgressFn)(uint32_t done_bytes, uint32_t total_bytes, const char *stage, void *ctx);

/**
 * @brief Initializes an EdLink handle into a clean disconnected state.
 *
 * Preconditions: ed != NULL.
 * @param ed Link context to initialize.
 */
void ed_init_ctx(EdLink *ed);

/**
 * @brief Connects to a Mega EverDrive PRO/CORE over USB CDC serial.
 *
 * Scans `/dev/ttyACM*`, `/dev/ttyUSB*`, and `/dev/cu.usbmodem*` when `port_path` is NULL/empty,
 * configures raw 921600 8N1 termios, runs the 66-zero sync + `CMD_STATUS2`/`CMD_STATUS` probe,
 * and verifies protocol ID `0x05`.
 *
 * Preconditions: ed != NULL.
 * @param ed        Link context.
 * @param port_path Explicit serial device path, or NULL/"" for auto-scan.
 * @return 0 on success, -1 on failure (reason stored in `ed->last_err`).
 */
int ed_connect_serial(EdLink *ed, const char *port_path);

/**
 * @brief Attaches an EdLink handle to an arbitrary bidirectional FD pair for wire-level testing.
 *
 * Preconditions: ed != NULL, rd_fd >= 0, wr_fd >= 0.
 * @param ed       Link context.
 * @param rd_fd    Readable file descriptor.
 * @param wr_fd    Writable file descriptor.
 * @param do_probe Non-zero to run the 66-zero sync + `CMD_STATUS2`/`CMD_STATUS` handshake.
 * @return 0 on success, -1 on handshake error.
 */
int ed_connect_fdpair(EdLink *ed, int rd_fd, int wr_fd, int do_probe);

/**
 * @brief Connects an EdLink handle to the built-in `--mock` Mega EverDrive PRO simulator.
 *
 * Preconditions: ed != NULL.
 * @param ed Link context.
 * @return 0 on success, -1 on NULL input.
 */
int ed_connect_mock(EdLink *ed);

/**
 * @brief Closes any open transport file descriptors and marks the link disconnected.
 *
 * Preconditions: ed != NULL.
 * @param ed Link context.
 */
void ed_close(EdLink *ed);

/**
 * @brief Queries cartridge hardware/firmware metadata via `CMD_SYS_INF` (`0x26`).
 *
 * Preconditions: ed != NULL && ed->connected && out != NULL.
 * @param ed  Link context.
 * @param out Destination sysinfo structure.
 * @return 0 on success, -1 on error.
 */
int ed_get_sys_info(EdLink *ed, EdSysInfo *out);

/**
 * @brief Queries cartridge rail and RTC battery voltages via `CMD_GET_VDC` (`0x13`).
 *
 * Preconditions: ed != NULL && ed->connected && out != NULL.
 * @param ed  Link context.
 * @param out Destination voltage telemetry (millivolts).
 * @return 0 on success, -1 on error.
 */
int ed_get_vdc(EdLink *ed, EdVdcInfo *out);

/**
 * @brief Drives the cartridge bus reset pin via `CMD_HOST_RST` (`0x29`).
 *
 * Modes: `ED_HOST_RST_OFF` (0), `ED_HOST_RST_SOFT` (1, pin B27), `ED_HOST_RST_HARD` (2, pin B2 `/MRES`, required for 32X).
 *
 * Preconditions: ed != NULL && ed->connected.
 * @param ed   Link context.
 * @param mode Reset mode (`ED_HOST_RST_*`).
 * @return 0 on success, -1 on error.
 */
int ed_host_reset(EdLink *ed, uint8_t mode);

/**
 * @brief Reads cartridge FCI bus memory via `CMD_MEM_RD` (`0x19`).
 *
 * Enforces runtime PSRAM safety guard: accesses below `0x01000000` are rejected unless
 * the console is in reset or EverDrive OS menu mode.
 *
 * Preconditions: ed != NULL && ed->connected, buf != NULL or len == 0.
 * @param ed   Link context.
 * @param addr 32-bit FCI bus address.
 * @param buf  Destination buffer.
 * @param len  Byte count to read.
 * @return 0 on success, -1 on guard violation or I/O error.
 */
int ed_mem_rd(EdLink *ed, uint32_t addr, uint8_t *buf, size_t len);

/**
 * @brief Writes cartridge FCI bus memory via `CMD_MEM_WR` (`0x1A`).
 *
 * Enforces the runtime PSRAM guard (`addr >= 0x01000000` while game runs) and splits
 * exact 512-byte USB bulk writes into `256 + 256` bytes per `krikzz/edlink`.
 *
 * Preconditions: ed != NULL && ed->connected, buf != NULL or len == 0.
 * @param ed   Link context.
 * @param addr 32-bit FCI bus address.
 * @param buf  Source buffer.
 * @param len  Byte count to write.
 * @return 0 on success, -1 on guard violation or I/O error.
 */
int ed_mem_wr(EdLink *ed, uint32_t addr, const uint8_t *buf, size_t len);

/**
 * @brief Reads the 16-bit hardware mailbox register at `0x01800300`.
 *
 * Preconditions: ed != NULL && ed->connected && out_word != NULL.
 * @param ed       Link context.
 * @param out_word Receives decoded big-endian 16-bit mailbox word.
 * @return 0 on success, -1 on error.
 */
int ed_mbx_read(EdLink *ed, uint16_t *out_word);

/**
 * @brief Writes the 16-bit hardware mailbox register at `0x01800300`.
 *
 * Preconditions: ed != NULL && ed->connected.
 * @param ed   Link context.
 * @param word Value to write in big-endian byte order.
 * @return 0 on success, -1 on error.
 */
int ed_mbx_write(EdLink *ed, uint16_t word);

/**
 * @brief Pushes bytes into the cartridge FIFO buffer (`0x01810000`) for console consumption.
 *
 * Preconditions: ed != NULL && ed->connected, data != NULL or len == 0.
 * @param ed   Link context.
 * @param data Payload bytes.
 * @param len  Byte count.
 * @return 0 on success, -1 on error.
 */
int ed_fifo_wr(EdLink *ed, const uint8_t *data, size_t len);

/**
 * @brief Encodes and sends a 12-byte `"SEGC"` remote command into the cartridge FIFO.
 *
 * Preconditions: ed != NULL && ed->connected && cmd != NULL.
 * @param ed  Link context.
 * @param cmd Command struct to serialize and enqueue.
 * @return 0 on success, -1 on error.
 */
int ed_send_cmd(EdLink *ed, const MedProCmd *cmd);

/**
 * @brief Reads non-blocking bytes queued by the target console via `CMD_USB_WR`.
 *
 * Never issues outbound USB commands when empty; safe to call every poll loop tick.
 *
 * Preconditions: ed != NULL && ed->connected && out_buf != NULL && max_len > 0.
 * @param ed      Link context.
 * @param out_buf Destination byte buffer.
 * @param max_len Capacity of out_buf in bytes.
 * @return Number of bytes read (>= 0), or -1 on transport error/disconnect.
 */
int ed_usb_rx_nonblock(EdLink *ed, uint8_t *out_buf, size_t max_len);

/**
 * @brief Advances the internal `--mock` target simulation and emits periodic telemetry/logs.
 *
 * Preconditions: ed != NULL.
 * @param ed         Link context (no-op unless `ed->kind == ED_TRANSPORT_MOCK`).
 * @param elapsed_ms Milliseconds elapsed since previous tick.
 */
void ed_mock_tick(EdLink *ed, uint32_t elapsed_ms);

/**
 * @brief Opens a MicroSD file via `CMD_F_FOPN` (`0xC9`), creating parent directories if `ED_FA_MAKEPATH` is set.
 *
 * Preconditions: ed != NULL && ed->connected && path != NULL.
 * @return 0 on success, -1 on error.
 */
int ed_sd_file_open(EdLink *ed, const char *path, uint8_t mode);

/**
 * @brief Queries remaining bytes readable from the open MicroSD file via `CMD_F_AVB` (`0xD5`).
 *
 * Preconditions: ed != NULL && ed->connected && out_bytes != NULL.
 * @return 0 on success, -1 on error.
 */
int ed_sd_file_available(EdLink *ed, uint64_t *out_bytes);

/**
 * @brief Reads `len` bytes from the open MicroSD file via `CMD_F_FRD` (`0xCA`).
 *
 * Preconditions: ed != NULL && ed->connected, buf != NULL when len > 0.
 * @return 0 on success, -1 on error.
 */
int ed_sd_file_read(EdLink *ed, uint8_t *buf, size_t len, EdProgressFn cb, void *ctx);

/**
 * @brief Writes `len` bytes to the open MicroSD file via `CMD_F_FWR` (`0xCC`) in 1024-byte ACK chunks.
 *
 * Preconditions: ed != NULL && ed->connected, buf != NULL when len > 0.
 * @return 0 on success, -1 on error.
 */
int ed_sd_file_write(EdLink *ed, const uint8_t *buf, size_t len, EdProgressFn cb, void *ctx);

/**
 * @brief Closes the currently open MicroSD file via `CMD_F_FCLOSE` (`0xCE`).
 *
 * Preconditions: ed != NULL && ed->connected.
 * @return 0 on success, -1 on error.
 */
int ed_sd_file_close(EdLink *ed);

/**
 * @brief Uploads a complete file from host memory onto the cartridge MicroSD card.
 *
 * Preconditions: ed != NULL && ed->connected && sd_path != NULL.
 * @return 0 on success, -1 on error.
 */
int ed_sd_upload(EdLink *ed, const char *sd_path, const uint8_t *data, size_t len,
                 EdProgressFn cb, void *ctx);

/**
 * @brief Downloads a file from the cartridge MicroSD card into a heap buffer owned by the caller.
 *
 * Preconditions: ed != NULL && ed->connected && sd_path != NULL && out_buf != NULL && out_len != NULL.
 * @return 0 on success, -1 on error.
 */
int ed_sd_download(EdLink *ed, const char *sd_path, uint8_t **out_buf, size_t *out_len,
                   EdProgressFn cb, void *ctx);

/**
 * @brief Resets the console back into the EverDrive OS menu (without booting a ROM).
 *
 * Preconditions: ed != NULL && ed->connected.
 * @param ed       Link context.
 * @param hard_rst Non-zero to pulse pin B2 cold reset (needed when exiting 32X mode).
 * @return 0 on success, -1 on timeout or I/O failure.
 */
int ed_reboot_to_menu(EdLink *ed, int hard_rst);

/**
 * @brief Resets to the EverDrive OS menu, uploads a ROM (up to 16 MiB), and boots it via `*i`/`*s`.
 *
 * Preconditions: ed != NULL && ed->connected && rom_name != NULL && rom_data != NULL && rom_len > 0.
 * @param ed        Link context.
 * @param rom_name  Filename or path suffix under `usb-games/` (e.g. `"game.32x"` or `"rom.bin"`).
 * @param rom_data  ROM image bytes (<= 16 MiB).
 * @param rom_len   ROM length in bytes.
 * @param fpga_data Optional custom `.rbf` FPGA mapper bitstream (NULL for default SSF/MD mappers).
 * @param fpga_len  FPGA bitstream length in bytes.
 * @param hard_rst  Non-zero to assert B2 hard reset (recommended for 32X), 0 for soft B27 reset.
 * @param cb        Optional progress callback.
 * @param ctx       Opaque callback user pointer.
 * @return 0 on success, -1 on reset/SD/install error.
 */
int ed_flash_and_run(EdLink *ed, const char *rom_name, const uint8_t *rom_data, size_t rom_len,
                     const uint8_t *fpga_data, size_t fpga_len, int hard_rst,
                     EdProgressFn cb, void *ctx);

/**
 * @brief Fast-patches only the leading bytes (<= 512 KiB) of an existing SD ROM via `CMD_F_FPTR(0)` and reboots.
 *
 * Avoids re-uploading multi-megabyte banked assets during tight edit/compile cycles on SSF ROMs.
 *
 * Preconditions: ed != NULL && ed->connected && rom_name != NULL && code_data != NULL && code_len > 0.
 * @param ed        Link context.
 * @param rom_name  Existing filename under `usb-games/`.
 * @param code_data Leading code-page bytes (<= 524,288 bytes).
 * @param code_len  Patch byte length.
 * @param hard_rst  Non-zero to assert B2 hard reset (32X), 0 for soft reset.
 * @param cb        Optional progress callback.
 * @param ctx       Opaque callback user pointer.
 * @return 0 on success, -1 if existing SD file is absent/smaller or patching fails.
 */
int ed_patch_code_and_run(EdLink *ed, const char *rom_name, const uint8_t *code_data, size_t code_len,
                          int hard_rst, EdProgressFn cb, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* MEDPRO_EDLINK_PROTO_H */
