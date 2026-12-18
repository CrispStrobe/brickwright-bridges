/*
 * bw_bridge_nxt.c — Portable LEGO MINDSTORMS NXT Bluetooth SPP telegram codec.
 */
#include "bw_bridge_nxt.h"

#include <string.h>

static bool bw_nxt_valid_type(uint8_t t) {
    switch (t) {
        case BW_NXT_CMD_DIRECT_REPLY:
        case BW_NXT_CMD_SYSTEM_REPLY:
        case BW_NXT_REPLY:
        case BW_NXT_CMD_DIRECT_NO_REPLY:
        case BW_NXT_CMD_SYSTEM_NO_REPLY:
            return true;
        default:
            return false;
    }
}

void bw_nxt_parser_init(bw_nxt_parser_t *p) {
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
}

bw_status_t bw_nxt_validate_frame(const uint8_t *frame, size_t len) {
    if (!frame || len < 2u + BW_NXT_MIN_TELEGRAM) {
        return BW_ERR_BAD_FRAME;
    }
    uint16_t tlen = (uint16_t)frame[0] | ((uint16_t)frame[1] << 8);
    if (tlen < BW_NXT_MIN_TELEGRAM || tlen > BW_NXT_MAX_TELEGRAM) {
        return BW_ERR_BAD_FRAME;
    }
    if (len != (size_t)tlen + 2u) {
        return BW_ERR_BAD_FRAME;
    }
    if (!bw_nxt_valid_type(frame[2])) {
        return BW_ERR_BAD_FRAME;
    }
    return BW_OK;
}

bw_status_t bw_nxt_encode_frame(const uint8_t *telegram,
                                size_t telegram_len,
                                uint8_t *out_buf,
                                size_t out_cap,
                                size_t *out_len) {
    if (!telegram || !out_buf || !out_len) {
        return BW_ERR_INVALID_ARG;
    }
    if (telegram_len < BW_NXT_MIN_TELEGRAM || telegram_len > BW_NXT_MAX_TELEGRAM) {
        return BW_ERR_BAD_FRAME;
    }
    size_t total = telegram_len + 2u;
    if (total > out_cap) {
        return BW_ERR_OVERFLOW;
    }
    out_buf[0] = (uint8_t)(telegram_len & 0xFFu);
    out_buf[1] = (uint8_t)((telegram_len >> 8) & 0xFFu);
    memcpy(out_buf + 2u, telegram, telegram_len);
    *out_len = total;
    return BW_OK;
}

bw_status_t bw_nxt_build_keepalive(uint8_t *out_buf, size_t out_cap, size_t *out_len) {
    static const uint8_t keepalive[2] = { BW_NXT_CMD_DIRECT_NO_REPLY, BW_NXT_OP_KEEP_ALIVE };
    return bw_nxt_encode_frame(keepalive, sizeof(keepalive), out_buf, out_cap, out_len);
}

int bw_nxt_parser_feed(bw_nxt_parser_t *p,
                       const uint8_t *data,
                       size_t len,
                       bw_frame_cb_t cb,
                       void *ctx) {
    if (!p || (!data && len > 0u)) {
        return BW_ERR_INVALID_ARG;
    }

    int emitted = 0;
    for (size_t i = 0; i < len; ++i) {
        p->buf[p->pos++] = data[i];

        if (p->pos == 2u) {
            uint16_t tlen = (uint16_t)p->buf[0] | ((uint16_t)p->buf[1] << 8);
            if (tlen < BW_NXT_MIN_TELEGRAM || tlen > BW_NXT_MAX_TELEGRAM) {
                p->frames_err++;
                p->buf[0] = p->buf[1];
                p->pos = 1u;
                p->expected_total = 0u;
                continue;
            }
            p->expected_total = (uint16_t)(tlen + 2u);
        } else if (p->expected_total > 0u && p->pos == p->expected_total) {
            if (bw_nxt_validate_frame(p->buf, p->pos) == BW_OK) {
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
