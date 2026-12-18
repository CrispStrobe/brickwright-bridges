/*
 * bw_bridge_nxt.h — Portable LEGO MINDSTORMS NXT Bluetooth SPP telegram codec.
 *
 * NXT Bluetooth wire format (RFCOMM/SPP):
 *   [len_lo, len_hi] [cmd_type] [opcode] [payload...]
 *
 * where `len = (len_hi << 8) | len_lo` is the telegram byte count AFTER the
 * 2-byte length prefix (minimum 2 bytes: cmd_type + opcode).
 */
#ifndef BW_BRIDGE_NXT_H
#define BW_BRIDGE_NXT_H

#include "bw_bridge_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BW_NXT_MIN_TELEGRAM 2u
/* Standard NXT BT telegram limit is 64 bytes; allow 256 for extended tools. */
#define BW_NXT_MAX_TELEGRAM 256u
#define BW_NXT_MAX_FRAME    (2u + BW_NXT_MAX_TELEGRAM)

/* NXT telegram command / reply types. */
#define BW_NXT_CMD_DIRECT_REPLY    0x00u
#define BW_NXT_CMD_SYSTEM_REPLY    0x01u
#define BW_NXT_REPLY               0x02u
#define BW_NXT_CMD_DIRECT_NO_REPLY 0x80u
#define BW_NXT_CMD_SYSTEM_NO_REPLY 0x81u

/* Common NXT opcodes useful to the bridge itself. */
#define BW_NXT_OP_GET_BATTERY      0x0Bu
#define BW_NXT_OP_KEEP_ALIVE       0x0Du

typedef struct {
    uint8_t  buf[BW_NXT_MAX_FRAME];
    size_t   pos;
    uint16_t expected_total;
    uint32_t frames_ok;
    uint32_t frames_err;
} bw_nxt_parser_t;

void bw_nxt_parser_init(bw_nxt_parser_t *p);

/*
 * Feed arbitrary bytes from BLE RX or Classic-BT SPP RX.
 * Emits complete, length-prefixed NXT frames to `cb`.
 */
int bw_nxt_parser_feed(bw_nxt_parser_t *p,
                       const uint8_t *data,
                       size_t len,
                       bw_frame_cb_t cb,
                       void *ctx);

bw_status_t bw_nxt_validate_frame(const uint8_t *frame, size_t len);

bw_status_t bw_nxt_encode_frame(const uint8_t *telegram,
                                size_t telegram_len,
                                uint8_t *out_buf,
                                size_t out_cap,
                                size_t *out_len);

/*
 * Write a 4-byte NXT KEEP_ALIVE no-reply Bluetooth frame ([0x02, 0x00, 0x80, 0x0D])
 * into `out_buf` (must be at least 4 bytes).
 */
bw_status_t bw_nxt_build_keepalive(uint8_t *out_buf, size_t out_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* BW_BRIDGE_NXT_H */
