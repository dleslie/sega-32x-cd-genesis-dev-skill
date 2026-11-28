/*
 * edio_32x_wram.s - Position-independent Motorola 68000 WRAM trampoline for Sega 32X EDIO access.
 *
 * Why WRAM + RV=1 is mandatory on real Sega 32X hardware:
 *   When 32X ADEN=1, Genesis cartridge writes to 0xA130D0..DF (EDIO) fail unless 0xA15107 bit 0
 *   (RV) is set to 1, and setting RV=1 temporarily remaps 68000 cartridge space from 0x880000
 *   to 0x000000 while stalling SH-2 ROM reads. Therefore all EDIO accesses MUST execute from
 *   Genesis Work RAM (0xFF0000+) while both SH-2 CPUs are parked in SDRAM (e.g. SR.I = 15).
 *
 * Copy [edio_wram_tramp_start .. edio_wram_tramp_end] into 68000 WRAM at boot and call via
 * WRAM base + symbol offset, or merge inside your 68000 boot stub's existing WRAM block.
 *
 * SPDX-License-Identifier: MIT
 */

        .equ    MARS_DREQ_CTL_LO, 0xA15107      /* Bit 0 = RV: 1 exposes cart EDIO/SSF write signals */
        .equ    EDIO_FIFODATA,    0xA130D1      /* Mega EverDrive PRO FIFO byte port (odd byte) */
        .equ    EDIO_FIFOSTAT,    0xA130D2      /* Bit 15: CPU_RXF (1=empty), Bit 14: ARM_RXF (1=writable), [10:0]: RX count */
        .equ    EDIO_SYSSTAT,     0xA130D4      /* Read signature 0x55A* with bit 3 toggling per read */
        .equ    EDIO_MBX,         0xA130DE      /* 16-bit hardware mailbox mirrored at FCI 0x01800300 */
        .equ    EDIO_MAX_RX,      16

        .text
        .align  2

        .globl  edio_wram_tramp_start
        .globl  edio_wram_tramp_end
        .globl  edio_wram_probe
        .globl  edio_wram_poll_rx
        .globl  edio_wram_usb_tx

edio_wram_tramp_start:

/*
 * edio_wram_probe - Zero-write detection of Mega EverDrive PRO/CORE via SYSSTAT strobe.
 *
 * Preconditions: Running in 68000 WRAM; SH-2s safely in SDRAM.
 * Input:   d0.w = initial 16-bit mailbox seed value to write if PRO/CORE detected.
 * Returns: d0.w = 1 if detected (after draining stale RX FIFO and seeding MBX), else 0.
 */
edio_wram_probe:
        movem.l d1-d3, -(sp)
        move.w  d0, d3                  | Preserve caller mailbox seed
        bset    #0, MARS_DREQ_CTL_LO    | RV=1: expose cartridge 0xA130D0..DF
        move.w  EDIO_SYSSTAT, d1
        move.w  EDIO_SYSSTAT, d2
        move.w  d1, d0
        andi.w  #0xFFF0, d0
        cmpi.w  #0x55A0, d0             | Verify first read matches 0x55A* signature
        bne.s   .ep_absent
        move.w  d2, d0
        andi.w  #0xFFF0, d0
        cmpi.w  #0x55A0, d0             | Verify second read matches 0x55A* signature
        bne.s   .ep_absent
        eor.w   d1, d2
        btst    #3, d2                  | Bit 3 (STATUS_STROBE) must toggle between reads
        beq.s   .ep_absent
        move.w  #2047, d1               | Bound drain to 2 KiB FIFO capacity
.ep_drain:
        move.w  EDIO_FIFOSTAT, d2
        andi.w  #0x07FF, d2             | Low 11 bits hold unread host->68k byte count
        beq.s   .ep_ready
        move.b  EDIO_FIFODATA, d0
        dbra    d1, .ep_drain
.ep_ready:
        move.w  d3, EDIO_MBX            | Seed caller health signature into mailbox
        moveq   #1, d0
        bra.s   .ep_done
.ep_absent:
        moveq   #0, d0
.ep_done:
        bclr    #0, MARS_DREQ_CTL_LO    | RV=0: restore SH-2 ROM mapping
        movem.l (sp)+, d1-d3
        rts

/*
 * edio_wram_poll_rx - Updates EDIO->MBX and drains up to EDIO_MAX_RX bytes from RX FIFO.
 *
 * Preconditions: Running in 68000 WRAM; SH-2s safely in SDRAM; a3 -> writable WRAM buffer (>= 16 B).
 * Input:   d0.w = 16-bit MBX value, a3 = destination WRAM buffer.
 * Returns: d0.w = byte count read (0..16); a3 preserved at caller (clobbered locally).
 */
edio_wram_poll_rx:
        movem.l d1-d2/a2-a3, -(sp)
        bset    #0, MARS_DREQ_CTL_LO    | RV=1: expose cartridge EDIO registers
        move.w  d0, EDIO_MBX
        move.w  EDIO_FIFOSTAT, d1
        andi.w  #0x07FF, d1             | Extract unread host->68k FIFO byte count
        beq.s   .erx_empty
        cmpi.w  #EDIO_MAX_RX, d1
        ble.s   .erx_go
        moveq   #EDIO_MAX_RX, d1        | Clamp per-poll burst so RV=1 stall remains brief
.erx_go:
        move.w  d1, d0                  | Save return byte count before dbra decrements d1
        subq.w  #1, d1
        lea     EDIO_FIFODATA, a2
.erx_loop:
        move.b  (a2), (a3)+
        dbra    d1, .erx_loop
        bra.s   .erx_done
.erx_empty:
        moveq   #0, d0
.erx_done:
        bclr    #0, MARS_DREQ_CTL_LO    | RV=0: restore SH-2 ROM mapping
        movem.l (sp)+, d1-d2/a2-a3
        rts

/*
 * edio_wram_usb_tx - Sends CMD_USB_WR (0x22) + payload bytes from WRAM to host USB CDC when ready.
 *
 * Preconditions: Running in 68000 WRAM; SH-2s in SDRAM; a3 -> WRAM payload; 1 <= d3.w <= 1024.
 * Input:   d3.w = payload length in bytes, a3 = source WRAM buffer.
 * Returns: d0.w = 1 if transmitted, 0 if TX FIFO busy (non-blocking backpressure).
 */
edio_wram_usb_tx:
        movem.l d1/d3/a2-a3, -(sp)
        bset    #0, MARS_DREQ_CTL_LO    | RV=1: expose cartridge EDIO registers
        move.w  EDIO_FIFOSTAT, d0
        btst    #14, d0                 | FIFO_ARM_RXF (bit 14): 1 = 68k->USB FIFO is empty
        beq.s   .etx_busy
        lea     EDIO_FIFODATA, a2
        move.b  #0x2B, (a2)             | '+' framing magic
        move.b  #0xD4, (a2)             | '+' ^ 0xFF
        move.b  #0x22, (a2)             | CMD_USB_WR
        move.b  #0xDD, (a2)             | CMD_USB_WR ^ 0xFF
        move.w  d3, d1
        lsr.w   #8, d1
        move.b  d1, (a2)                | Big-endian length high byte
        move.b  d3, (a2)                | Big-endian length low byte
        subq.w  #1, d3
.etx_loop:
        move.b  (a3)+, (a2)
        dbra    d3, .etx_loop
        moveq   #1, d0
        bra.s   .etx_done
.etx_busy:
        moveq   #0, d0
.etx_done:
        bclr    #0, MARS_DREQ_CTL_LO    | RV=0: restore SH-2 ROM mapping
        movem.l (sp)+, d1/d3/a2-a3
        rts

        .align  2
edio_wram_tramp_end:
