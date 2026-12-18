/*
 * bw_bridge_ev3.c — Portable EV3 Direct/System Command framing codec.
 */
#include "bw_bridge_ev3.h"

#include <string.h>

static bool bw_ev3_valid_type(uint8_t t) {
    switch (t) {
        case BW_EV3_CMD_DIRECT_REPLY:
        case BW_EV3_CMD_SYSTEM_REPLY:
        case BW_EV3_REPLY_DIRECT_OK:
        case BW_EV3_REPLY_SYSTEM_OK:
        case BW_EV3_REPLY_DIRECT_ERR:
        case BW_EV3_REPLY_SYSTEM_ERR:
        case BW_EV3_CMD_DIRECT_NO_REPLY:
        case BW_EV3_CMD_SYSTEM_NO_REPLY:
            return true;
        default:
            return false;
    }
}

void bw_ev3_parser_init(bw_ev3_parser_t *p) {
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
}

bw_status_t bw_ev3_validate_frame(const uint8_t *frame, size_t len) {
    if (!frame || len < 2u + BW_EV3_MIN_PAYLOAD) {
        return BW_ERR_BAD_FRAME;
    }
    uint16_t payload_len = (uint16_t)frame[0] | ((uint16_t)frame[1] << 8);
    if (payload_len < BW_EV3_MIN_PAYLOAD || payload_len > BW_EV3_MAX_PAYLOAD) {
        return BW_ERR_BAD_FRAME;
    }
    if (len != (size_t)payload_len + 2u) {
        return BW_ERR_BAD_FRAME;
    }
    /* Byte 4 is the EV3 command/reply type after [len_lo, len_hi, cnt_lo, cnt_hi]. */
    if (!bw_ev3_valid_type(frame[4])) {
        return BW_ERR_BAD_FRAME;
    }
    return BW_OK;
}

bw_status_t bw_ev3_encode_frame(const uint8_t *payload,
                                size_t payload_len,
                                uint8_t *out_buf,
                                size_t out_cap,
                                size_t *out_len) {
    if (!payload || !out_buf || !out_len) {
        return BW_ERR_INVALID_ARG;
    }
    if (payload_len < BW_EV3_MIN_PAYLOAD || payload_len > BW_EV3_MAX_PAYLOAD) {
        return BW_ERR_BAD_FRAME;
    }
    size_t total = payload_len + 2u;
    if (total > out_cap) {
        return BW_ERR_OVERFLOW;
    }
    out_buf[0] = (uint8_t)(payload_len & 0xFFu);
    out_buf[1] = (uint8_t)((payload_len >> 8) & 0xFFu);
    memcpy(out_buf + 2u, payload, payload_len);
    *out_len = total;
    return BW_OK;
}

int bw_ev3_parser_feed(bw_ev3_parser_t *p,
                       const uint8_t *data,
                       size_t len,
                       bw_frame_cb_t cb,
                       void *ctx) {
    if (!p || (!data && len > 0u)) {
        return BW_ERR_INVALID_ARG;
    }

    int emitted = 0;
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        p->buf[p->pos++] = b;

        if (p->pos == 2u) {
            uint16_t payload_len = (uint16_t)p->buf[0] | ((uint16_t)p->buf[1] << 8);
            if (payload_len < BW_EV3_MIN_PAYLOAD || payload_len > BW_EV3_MAX_PAYLOAD) {
                /* Shift by 1 byte to resync on corrupted stream prefix. */
                p->frames_err++;
                p->buf[0] = p->buf[1];
                p->pos = 1u;
                p->expected_total = 0u;
                continue;
            }
            p->expected_total = (uint16_t)(payload_len + 2u);
        } else if (p->expected_total > 0u && p->pos == p->expected_total) {
            if (bw_ev3_validate_frame(p->buf, p->pos) == BW_OK) {
                p->frames_ok++;
                if (cb) {
                    cb(p->buf, p->pos, ctx);
                }
                emitted++;
            } else {
                p->frames_err++;
            }
            p->pos = 0u;
            p->expected_total = 0u;
        }
    }
    return emitted;
}
