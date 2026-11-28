// SPDX-License-Identifier: MIT

/**
 * @file edio_wire.h
 * @brief Shared pure-integer C11 binary wire protocol for Mega EverDrive PRO/CORE live profiling and debugging.
 *
 * Designed for direct sharing between Sega target CPUs (Genesis 68000, Sega CD Sub-68K, 32X SH-2),
 * host unit tests, and the portable SBC USB network bridge daemon (`medpro_bridge`).
 */

#ifndef MEDPRO_EDIO_WIRE_H
#define MEDPRO_EDIO_WIRE_H

#if defined(SGDK_GCC)
#include <genesis.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define MEDPRO_WIRE_VER       1u

#define MEDPRO_TELEM_MAGIC    0x53454754u /* "SEGT" */
#define MEDPRO_CMD_MAGIC      0x53454743u /* "SEGC" */
#define MEDPRO_MEM_MAGIC      0x5345474Du /* "SEGM" */

#define MEDPRO_TELEM_SIZE     68u
#define MEDPRO_CMD_SIZE       12u
#define MEDPRO_MEM_SIZE       48u
#define MEDPRO_MEM_MAX_DATA   32u

/* Telemetry status flags bitfield (uint16_t flags at bytes 8..9 of MedProTelem wire frame) */
#define MEDPRO_FLAG_PAUSED    (1u << 0)
#define MEDPRO_FLAG_P2_ACTIVE (1u << 1)
#define MEDPRO_FLAG_DEBUG_HUD (1u << 2)
#define MEDPRO_FLAG_USER0     (1u << 4)
#define MEDPRO_FLAG_USER1     (1u << 5)
#define MEDPRO_FLAG_USER2     (1u << 6)
#define MEDPRO_FLAG_USER3     (1u << 7)

/**
 * @brief Target console platform identifiers embedded in MedProTelem byte 5.
 */
typedef enum {
    MEDPRO_PLAT_GENESIS = 0u,
    MEDPRO_PLAT_32X     = 1u,
    MEDPRO_PLAT_SEGACD  = 2u,
    MEDPRO_PLAT_TOWER   = 3u
} MedProPlatform;

/**
 * @brief Remote debug command opcodes sent from host/SBC to cartridge FIFO (`"SEGC"`).
 */
typedef enum {
    MEDPRO_OP_PING       = 0x01u,
    MEDPRO_OP_SET_STREAM = 0x02u, /* arg[0]=enable (0|1), arg[1]=frame divisor (1..60) */
    MEDPRO_OP_SET_FLAG   = 0x03u, /* arg[0]=flag bit (0..15), arg[1]=0|1 */
    MEDPRO_OP_SET_SCENE  = 0x04u, /* arg[0]=scene_id, arg[1]=sub_id */
    MEDPRO_OP_VPAD       = 0x05u, /* arg[0..1]=be16 pad mask, arg[2]=ttl frames, arg[3]=port (0|1) */
    MEDPRO_OP_PEEK_MEM   = 0x06u, /* arg[0..3]=be32 target address */
    MEDPRO_OP_POKE_U16   = 0x07u, /* arg[0..1]=be16 var_id, arg[2..3]=be16 value */
    MEDPRO_OP_USER_BASE  = 0x80u  /* 0x80..0xFF reserved for project-defined user opcodes */
} MedProCmdOp;

/**
 * @brief Unpacked 68-byte generic multi-CPU profiling and hardware telemetry frame (`"SEGT"`).
 */
typedef struct {
    uint8_t  version;
    uint8_t  platform;
    uint16_t seq;
    uint16_t flags;
    uint8_t  fps;
    uint8_t  scene_id;
    uint16_t frame_time_ms;
    uint8_t  master_sh2_pct;
    uint8_t  slave_sh2_pct;
    uint8_t  m68k_pct;
    uint8_t  z80_pct;
    uint16_t sim_us;
    uint16_t render_us;
    uint16_t audio_us;
    uint16_t vblank_wait_us;
    uint16_t phase_us[4];
    uint16_t bank_swaps_per_sec;
    uint8_t  ram_free_256b;
    uint8_t  stack_watermark_256b;
    uint8_t  bank_slot6;
    uint8_t  bank_slot7;
    uint8_t  master_ccr;
    uint8_t  slave_ccr;
    uint16_t m68k_heartbeat;
    uint16_t pad1_raw;
    uint16_t pad2_raw;
    uint8_t  fault_vec;
    uint8_t  timeout_count;
    uint32_t fault_pc;
    uint16_t user[6];
} MedProTelem;

/**
 * @brief Unpacked 12-byte host-to-console remote command frame (`"SEGC"`).
 */
typedef struct {
    uint8_t version;
    uint8_t op;
    uint8_t arg[4];
} MedProCmd;

/**
 * @brief Unpacked 48-byte console-to-host memory peek response frame (`"SEGM"`).
 */
typedef struct {
    uint8_t  version;
    uint8_t  len;
    uint16_t seq;
    uint32_t addr;
    uint8_t  data[MEDPRO_MEM_MAX_DATA];
} MedProMem;

/**
 * @brief Incremental byte-stream parser with sliding magic resynchronization for `"SEGC"` commands.
 */
typedef struct {
    uint8_t buf[MEDPRO_CMD_SIZE];
    uint8_t pos;
} MedProRxParser;

/**
 * @brief Computes standard CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over a byte buffer.
 *
 * Preconditions: data != NULL when len > 0.
 * @param data Input byte array.
 * @param len  Byte count to hash.
 * @return 16-bit CRC checksum.
 */
uint16_t medpro_crc16(const uint8_t *data, size_t len);

/**
 * @brief Serializes a MedProTelem snapshot into a 68-byte big-endian `"SEGT"` wire frame with CRC-16.
 *
 * Preconditions: t != NULL, out != NULL.
 * @param t   Source telemetry structure.
 * @param out Destination 68-byte buffer.
 * @return MEDPRO_TELEM_SIZE (68) on success, 0 on NULL input.
 */
size_t medpro_pack_telem(const MedProTelem *t, uint8_t out[MEDPRO_TELEM_SIZE]);

/**
 * @brief Validates magic/version/CRC-16 and decodes a 68-byte `"SEGT"` wire frame into MedProTelem.
 *
 * Preconditions: in != NULL, out != NULL.
 * @param in  Source 68-byte wire frame.
 * @param out Destination decoded struct.
 * @return 1 on valid frame, 0 on magic/version/CRC mismatch or NULL input.
 */
int medpro_unpack_telem(const uint8_t in[MEDPRO_TELEM_SIZE], MedProTelem *out);

/**
 * @brief Serializes a MedProCmd command into a 12-byte big-endian `"SEGC"` wire frame with CRC-16.
 *
 * Preconditions: c != NULL, out != NULL.
 * @param c   Source command struct.
 * @param out Destination 12-byte buffer.
 * @return MEDPRO_CMD_SIZE (12) on success, 0 on NULL input.
 */
size_t medpro_pack_cmd(const MedProCmd *c, uint8_t out[MEDPRO_CMD_SIZE]);

/**
 * @brief Validates magic/version/CRC-16 and decodes a 12-byte `"SEGC"` wire frame into MedProCmd.
 *
 * Preconditions: in != NULL, out != NULL.
 * @param in  Source 12-byte wire frame.
 * @param out Destination decoded command struct.
 * @return 1 on valid frame, 0 on magic/version/CRC mismatch or NULL input.
 */
int medpro_unpack_cmd(const uint8_t in[MEDPRO_CMD_SIZE], MedProCmd *out);

/**
 * @brief Serializes a MedProMem peek response into a 48-byte big-endian `"SEGM"` frame with CRC-16.
 *
 * Preconditions: m != NULL, out != NULL.
 * @param m   Source memory peek struct (m->len clamped to MEDPRO_MEM_MAX_DATA).
 * @param out Destination 48-byte buffer.
 * @return MEDPRO_MEM_SIZE (48) on success, 0 on NULL input.
 */
size_t medpro_pack_mem(const MedProMem *m, uint8_t out[MEDPRO_MEM_SIZE]);

/**
 * @brief Validates magic/version/length/CRC-16 and decodes a 48-byte `"SEGM"` wire frame.
 *
 * Preconditions: in != NULL, out != NULL.
 * @param in  Source 48-byte wire frame.
 * @param out Destination memory peek struct.
 * @return 1 on valid frame, 0 on invalid frame or NULL input.
 */
int medpro_unpack_mem(const uint8_t in[MEDPRO_MEM_SIZE], MedProMem *out);

/**
 * @brief Resets incremental `"SEGC"` command stream parser state.
 *
 * Preconditions: p != NULL.
 * @param p Parser state to initialize.
 */
void medpro_rx_init(MedProRxParser *p);

/**
 * @brief Feeds one received byte into the incremental `"SEGC"` command parser.
 *
 * Handles arbitrary chunk splits, leading garbage, and overlapping headers via sliding resync.
 *
 * Preconditions: p != NULL, out != NULL.
 * @param p    Parser state.
 * @param byte Next byte read from EDIO FIFO.
 * @param out  Populated when a complete valid command frame is decoded.
 * @return 1 when *out contains a newly decoded command, 0 otherwise.
 */
int medpro_rx_feed(MedProRxParser *p, uint8_t byte, MedProCmd *out);

/**
 * @brief Packs compact status fields into the 16-bit EDIO hardware mailbox (`0xA130DE` / `0x01800300`).
 *
 * Bit layout: `[15:10]` = fps (0..63), `[9:5]` = scene_id (0..31), `[4:0]` = health/status bits (0..31).
 *
 * @param fps      Frames per second (clamped to 6 bits, 0..63).
 * @param scene_id Scene identifier (masked to 5 bits, 0..31).
 * @param health   Health/fault code (masked to 5 bits, 0..31; 0 = nominal).
 * @return Encoded 16-bit mailbox word.
 */
uint16_t medpro_mbx_encode(uint8_t fps, uint8_t scene_id, uint8_t health);

/**
 * @brief Decodes the 16-bit EDIO hardware mailbox word packed by medpro_mbx_encode().
 *
 * Preconditions: none (NULL output pointers are skipped).
 * @param mbx          Raw 16-bit mailbox word read from 0x01800300.
 * @param out_fps      Optional decoded FPS (0..63).
 * @param out_scene_id Optional decoded scene identifier (0..31).
 * @param out_health   Optional decoded health/fault code (0..31).
 */
void medpro_mbx_decode(uint16_t mbx, uint8_t *out_fps, uint8_t *out_scene_id, uint8_t *out_health);

#ifdef __cplusplus
}
#endif

#endif /* MEDPRO_EDIO_WIRE_H */
