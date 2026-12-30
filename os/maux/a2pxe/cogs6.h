/* cogs6.h -- A2-2368: the A2CoGS (RP2350/W5500) Slot-6 FIFO shim for a payload that is not the
 * maux kernel's cogs.drv. The card contract is docs/architecture/a2cogs-slot6-transport.md and
 * os/maux/direct/drv/cogs-abi.md (techref 1.51+): sixteen registers at $C080 + slot*16, frames
 * [OPCODE][LEN_LO][LEN_HI][PAYLOAD] over two FIFOs, sockets 0-3 outbound TCP only.
 *
 * This header is the guest side of that contract, sized for a loadable payload (the A2BENCH
 * resident window at $8000-$BEFF has 3 bytes to spare, so the data path cannot live there; see
 * bench.c's read-only probe, which only reports CAP_COGS). All I/O is by absolute offset from
 * the slot base: no indexed store to a hardware register (a dummy read would pop a FIFO byte). */
#ifndef COGS6_H
#define COGS6_H

#include "a2pxe.h"

#define COGS6_SLOT      6
#define COGS6_BASE      (0xC080u + ((u16)COGS6_SLOT << 4))   /* $C0E0 ($C080 + 6*16) */

/* register offsets (techref ch. 2) */
#define CG_DATA         0
#define CG_STATUS       1
#define CG_RXLO         2
#define CG_RXHI         3
#define CG_CONTROL      4
#define CG_ID           5
#define CG_VERSION      6
#define CG_SYNC         10

#define CG_ST_RXAVAIL   0x80    /* STATUS bit 7: a card-to-host byte is there */
#define CG_ST_TXREADY   0x40    /* STATUS bit 6: the host-to-card FIFO takes a frame */
#define CG_CTRL_FLUSH_H2C 0x08  /* CONTROL bit 3 (resync step 1) */
#define CG_CTRL_FLUSH_C2H 0x04  /* CONTROL bit 2 (resync step 2) */

#define CG_OP_PING      0x00
#define CG_OP_CONNECT   0x10
#define CG_OP_SEND      0x11
#define CG_OP_CLOSE     0x12
#define CG_EV_PING      0x80
#define CG_EV_CONNECTED 0x90
#define CG_EV_DATA      0x91
#define CG_EV_CLOSED    0x92
#define CG_EV_ERROR     0x93
#define CG_EV_SEND_ACK  0x9A

#define CG_CAP_NET      0x01    /* PING caps bit 0: sockets usable */
#define CG_CARD_ID      0xA2
#define CG_MAX_SEND     2047u   /* SEND payload cap (2048) minus the socket byte */
#define CG_POLL_BUDGET  60000u  /* bounded polls per wait: a wait never spins forever */

/* BR_INFO capability bit 5 (tools/a2benchctl.py CAP_COGS) and transport 3 (CoGS TCP). */
#define CAP_COGS        32
#define TR_COGS         2

/* Read-only presence probe (cogs-abi.md): STATUS/ID/VERSION eight times each, no write.
 * Returns the steady VERSION byte, or 0 when no CoGS is in BASE (empty slot floats to $FF, a
 * W5100's +5 is an address byte, a changing VERSION is not a card we may write to). */
u8 cogs6_probe(volatile u8 *base);

/* Resync the FIFOs (flush H2C then C2H, wait for SYNC to move). 1 ok, 0 SYNC never moved. */
u8 cogs6_resync(volatile u8 *base);

/* Send one raw frame [op][len16][payload]. 1 ok, 0 TX never ready / payload over the cap. */
u8 cogs6_send_frame(volatile u8 *base, u8 op, const u8 *payload, u16 len);

/* Receive one whole card-to-host frame into BUF (CAP bytes). Returns 1 with OP and LEN set, 0 on
 * timeout (bounded by CG_POLL_BUDGET polls), -1 when the frame length is impossible. Other
 * frames are the caller's to skip by *OP; this never returns a partial frame. */
int cogs6_recv_frame(volatile u8 *base, u8 *op, u8 *buf, u16 cap, u16 *len);

/* PING: 1 and *CAPS when the $80 reply is well formed. */
u8 cogs6_ping(volatile u8 *base, u8 *caps);

/* CONNECT sock (0-3) to HOST_IP:PORT (port big-endian, as in the a2pxe netboot block).
 * Waits for CONNECTED with result 0. 1 ok, 0 refused/timeout/error-event. */
u8 cogs6_connect(volatile u8 *base, u8 sock, const u8 *host_ip, const u8 *port_be);

/* SEND DATA on an open socket, in <=2047-byte frames, skipping events until its SEND_ACK.
 * 1 ok, 0 refused/timeout. */
u8 cogs6_send_data(volatile u8 *base, u8 sock, const u8 *data, u16 len);

/* One non-blocking poll for stream bytes: copies up to CAP bytes of one DATA event for SOCK
 * into BUF and returns their count (0 = nothing for this socket right now). Events for other
 * sockets and non-DATA events are consumed and skipped, never returned as stream bytes. */
u16 cogs6_poll_data(volatile u8 *base, u8 sock, u8 *buf, u16 cap);

/* CLOSE sock. Best effort: the frame is written, no reply is awaited. */
void cogs6_close(volatile u8 *base, u8 sock);

#endif
