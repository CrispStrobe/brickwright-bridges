/*
 * bw_bridge_rcx.h — Portable LEGO RCX 38 kHz IR framing codec & echo filter.
 *
 * Clean-room implementation based on Kekoa Proudfoot's "RCX Internals" (1998)
 * and Brickwright's rcx-protocol.js / firmware/ir-tower contract:
 *
 *   Wire frame (2400 baud, 8-O-1 on 38 kHz carrier, active-low IR LED):
 *     0x55 0xFF 0x00  Op ~Op  D0 ~D0 ... Dn ~Dn  Ck ~Ck
 *   where Ck = (Op + D0 + ... + Dn) & 0xFF.
 *   Bit 3 (0x08) of Op is the alternating toggle bit.
 *
 * Half-duplex IR towers receive their own transmitted bytes back on the TSOP
 * receiver pin. `bw_rcx_echo_filter_t` strips local TX echo cleanly before
 * forwarding genuine RCX replies over BLE.
 */
#ifndef BW_BRIDGE_RCX_H
#define BW_BRIDGE_RCX_H

#include "bw_bridge_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BW_RCX_HEADER_0 0x55u
#define BW_RCX_HEADER_1 0xFFu
#define BW_RCX_HEADER_2 0x00u
#define BW_RCX_TOGGLE_BIT 0x08u

/* Maximum uncomplemented payload (opcode + data, excluding checksum). */
#define BW_RCX_MAX_PAYLOAD 256u
/* Maximum encoded wire frame: 3 header + 2 * (max_payload + 1 checksum). */
#define BW_RCX_MAX_WIRE    (3u + 2u * (BW_RCX_MAX_PAYLOAD + 1u))

/*
 * Encode an RCX opcode + parameter bytes into a complete wire frame:
 *   55 FF 00  op ~op  d0 ~d0 ... ck ~ck
 * `payload[0]` is the opcode (with or without toggle bit already applied).
 */
bw_status_t bw_rcx_encode_frame(const uint8_t *payload,
                                size_t payload_len,
                                uint8_t *out_wire,
                                size_t out_cap,
                                size_t *out_len);

/*
 * Decode and validate a complete RCX wire frame (starting with 55 FF 00).
 * Verifies every complement pair (`b + ~b == 0xFF`) and the trailing checksum.
 * Writes the uncomplemented `[op, d0, ..., dn]` bytes to `out_payload`.
 */
bw_status_t bw_rcx_decode_frame(const uint8_t *wire,
                                size_t wire_len,
                                uint8_t *out_payload,
                                size_t out_cap,
                                size_t *out_len);

/*
 * Validate an RCX wire frame without copying its payload.
 */
bw_status_t bw_rcx_validate_wire(const uint8_t *wire, size_t wire_len);

/*
 * Streaming RCX wire-frame parser.
 * Because RCX frames have no explicit length field on the wire (reply lengths
 * vary by opcode), a frame completes either when:
 *   1. A valid checksum matches and the caller calls `bw_rcx_parser_flush()`
 *      (e.g., on an inter-byte UART idle gap > ~15 ms at 2400 baud), OR
 *   2. A new `0x55 0xFF 0x00` header arrives while a valid frame is buffered.
 */
typedef struct {
    uint8_t  wire[BW_RCX_MAX_WIRE];
    size_t   pos;
    uint8_t  hdr_match; /* 0..3 bytes of 55 FF 00 matched */
    bool     in_frame;
    uint32_t frames_ok;
    uint32_t frames_err;
} bw_rcx_parser_t;

void bw_rcx_parser_init(bw_rcx_parser_t *p);

/*
 * Feed raw wire bytes (e.g., from BLE RX or UART RX after echo filtering).
 * Emits complete validated wire frames to `cb`.
 */
int bw_rcx_parser_feed(bw_rcx_parser_t *p,
                       const uint8_t *data,
                       size_t len,
                       bw_frame_cb_t cb,
                       void *ctx);

/*
 * Flush any buffered RCX frame (call after an inter-frame idle timeout).
 * Returns 1 if a valid frame was emitted, 0 if empty/incomplete, or negative
 * if the buffered bytes were invalid (which resets the parser).
 */
int bw_rcx_parser_flush(bw_rcx_parser_t *p, bw_frame_cb_t cb, void *ctx);

/*
 * Local IR echo suppressor for half-duplex 38 kHz transceivers.
 * Record bytes sent to the IR LED via `bw_rcx_echo_record_tx()`, then pass
 * received UART bytes through `bw_rcx_echo_filter_rx()`.
 */
#define BW_RCX_ECHO_CAP 512u

typedef struct {
    uint8_t  queue[BW_RCX_ECHO_CAP];
    size_t   head;
    size_t   count;
    bool     enabled;
    uint32_t echoed_dropped;
} bw_rcx_echo_filter_t;

void bw_rcx_echo_init(bw_rcx_echo_filter_t *f, bool enabled);
void bw_rcx_echo_reset(bw_rcx_echo_filter_t *f);
void bw_rcx_echo_record_tx(bw_rcx_echo_filter_t *f, const uint8_t *data, size_t len);

/*
 * Filter `in[0..in_len)` into `out[0..out_cap)`. Returns number of non-echo
 * bytes written to `out`.
 */
size_t bw_rcx_echo_filter_rx(bw_rcx_echo_filter_t *f,
                             const uint8_t *in,
                             size_t in_len,
                             uint8_t *out,
                             size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* BW_BRIDGE_RCX_H */
