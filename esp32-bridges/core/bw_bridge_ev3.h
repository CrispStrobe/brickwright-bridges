/*
 * bw_bridge_ev3.h — Portable EV3 Direct/System Command framing codec.
 *
 * EV3 wire format over Bluetooth Classic RFCOMM (SPP) and USB/HID:
 *   [len_lo, len_hi] [counter_lo, counter_hi] [type] [payload...]
 *
 * where `len = (len_hi << 8) | len_lo` is the byte count of everything AFTER
 * the 2-byte length header (minimum 3 bytes: 2-byte message counter + 1-byte
 * command/reply type).
 */
#ifndef BW_BRIDGE_EV3_H
#define BW_BRIDGE_EV3_H

#include "bw_bridge_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum EV3 payload length supported by the bridge buffer (excluding 2-byte len). */
#define BW_EV3_MAX_PAYLOAD 1024u
#define BW_EV3_MIN_PAYLOAD 3u
#define BW_EV3_MAX_FRAME   (2u + BW_EV3_MAX_PAYLOAD)

/* Standard EV3 command / reply type bytes. */
#define BW_EV3_CMD_DIRECT_REPLY     0x00u
#define BW_EV3_CMD_SYSTEM_REPLY     0x01u
#define BW_EV3_REPLY_DIRECT_OK      0x02u
#define BW_EV3_REPLY_SYSTEM_OK      0x03u
#define BW_EV3_REPLY_DIRECT_ERR     0x04u
#define BW_EV3_REPLY_SYSTEM_ERR     0x05u
#define BW_EV3_CMD_DIRECT_NO_REPLY  0x80u
#define BW_EV3_CMD_SYSTEM_NO_REPLY  0x81u

typedef struct {
    uint8_t  buf[BW_EV3_MAX_FRAME];
    size_t   pos;
    uint16_t expected_total; /* 2 + payload_len, 0 while reading header */
    uint32_t frames_ok;
    uint32_t frames_err;
} bw_ev3_parser_t;

void bw_ev3_parser_init(bw_ev3_parser_t *p);

/*
 * Feed arbitrary bytes (e.g., fragmented BLE writes or RFCOMM stream reads).
 * Invokes `cb(frame, total_len, ctx)` for every complete valid EV3 frame
 * (including the leading 2-byte little-endian length prefix).
 * Returns the number of complete frames emitted, or negative on invalid arg.
 */
int bw_ev3_parser_feed(bw_ev3_parser_t *p,
                       const uint8_t *data,
                       size_t len,
                       bw_frame_cb_t cb,
                       void *ctx);

/*
 * Validate a complete EV3 frame buffer (2-byte LE length + payload).
 */
bw_status_t bw_ev3_validate_frame(const uint8_t *frame, size_t len);

/*
 * Build a length-prefixed EV3 frame into `out_buf`.
 * Writes `2 + payload_len` bytes and stores total length in `*out_len`.
 */
bw_status_t bw_ev3_encode_frame(const uint8_t *payload,
                                size_t payload_len,
                                uint8_t *out_buf,
                                size_t out_cap,
                                size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* BW_BRIDGE_EV3_H */
