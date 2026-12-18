/*
 * bw_bridge_rcx.c — Portable LEGO RCX 38 kHz IR framing codec & echo filter.
 */
#include "bw_bridge_rcx.h"

#include <string.h>

bw_status_t bw_rcx_encode_frame(const uint8_t *payload,
                                size_t payload_len,
                                uint8_t *out_wire,
                                size_t out_cap,
                                size_t *out_len) {
    if (!payload || !out_wire || !out_len) {
        return BW_ERR_INVALID_ARG;
    }
    if (payload_len == 0u || payload_len > BW_RCX_MAX_PAYLOAD) {
        return BW_ERR_BAD_FRAME;
    }
    /* RCX Internals: opcode cannot be 0x55, 0xFF, or 0x00. */
    uint8_t op = payload[0];
    if (op == BW_RCX_HEADER_0 || op == BW_RCX_HEADER_1 || op == BW_RCX_HEADER_2) {
        return BW_ERR_BAD_FRAME;
    }

    size_t needed = 3u + 2u * (payload_len + 1u);
    if (needed > out_cap) {
        return BW_ERR_OVERFLOW;
    }

    out_wire[0] = BW_RCX_HEADER_0;
    out_wire[1] = BW_RCX_HEADER_1;
    out_wire[2] = BW_RCX_HEADER_2;

    uint8_t sum = 0u;
    size_t pos = 3u;
    for (size_t i = 0; i < payload_len; ++i) {
        uint8_t b = payload[i];
        sum = (uint8_t)(sum + b);
        out_wire[pos++] = b;
        out_wire[pos++] = (uint8_t)(~b);
    }
    out_wire[pos++] = sum;
    out_wire[pos++] = (uint8_t)(~sum);

    *out_len = pos;
    return BW_OK;
}

bw_status_t bw_rcx_decode_frame(const uint8_t *wire,
                                size_t wire_len,
                                uint8_t *out_payload,
                                size_t out_cap,
                                size_t *out_len) {
    if (!wire || !out_len) {
        return BW_ERR_INVALID_ARG;
    }
    /* Minimum valid frame: 3 header + 2 opcode + 2 checksum = 7 bytes. */
    if (wire_len < 7u || wire_len > BW_RCX_MAX_WIRE || ((wire_len - 3u) & 1u) != 0u) {
        return BW_ERR_BAD_FRAME;
    }
    if (wire[0] != BW_RCX_HEADER_0 || wire[1] != BW_RCX_HEADER_1 || wire[2] != BW_RCX_HEADER_2) {
        return BW_ERR_BAD_FRAME;
    }

    size_t pairs = (wire_len - 3u) / 2u;
    if (pairs < 2u) {
        return BW_ERR_BAD_FRAME;
    }
    size_t payload_len = pairs - 1u;
    if (out_payload && payload_len > out_cap) {
        return BW_ERR_OVERFLOW;
    }

    uint8_t sum = 0u;
    for (size_t i = 0; i < payload_len; ++i) {
        uint8_t b = wire[3u + 2u * i];
        uint8_t comp = wire[3u + 2u * i + 1u];
        if ((uint8_t)(b ^ comp) != 0xFFu) {
            return BW_ERR_COMPLEMENT;
        }
        sum = (uint8_t)(sum + b);
        if (out_payload) {
            out_payload[i] = b;
        }
    }

    uint8_t ck = wire[3u + 2u * payload_len];
    uint8_t ck_comp = wire[3u + 2u * payload_len + 1u];
    if ((uint8_t)(ck ^ ck_comp) != 0xFFu) {
        return BW_ERR_COMPLEMENT;
    }
    if (ck != sum) {
        return BW_ERR_CHECKSUM;
    }

    *out_len = payload_len;
    return BW_OK;
}

bw_status_t bw_rcx_validate_wire(const uint8_t *wire, size_t wire_len) {
    size_t dummy_len = 0u;
    return bw_rcx_decode_frame(wire, wire_len, NULL, 0u, &dummy_len);
}

void bw_rcx_parser_init(bw_rcx_parser_t *p) {
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
}

int bw_rcx_parser_flush(bw_rcx_parser_t *p, bw_frame_cb_t cb, void *ctx) {
    if (!p) {
        return BW_ERR_INVALID_ARG;
    }
    if (!p->in_frame || p->pos == 0u) {
        p->in_frame = false;
        p->pos = 0u;
        p->hdr_match = 0u;
        return 0;
    }

    bw_status_t st = bw_rcx_validate_wire(p->wire, p->pos);
    int result = 0;
    if (st == BW_OK) {
        p->frames_ok++;
        if (cb) {
            cb(p->wire, p->pos, ctx);
        }
        result = 1;
    } else {
        p->frames_err++;
        result = (int)st;
    }

    p->in_frame = false;
    p->pos = 0u;
    p->hdr_match = 0u;
    return result;
}

int bw_rcx_parser_feed(bw_rcx_parser_t *p,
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

        if (!p->in_frame) {
            if (p->hdr_match == 0u && b == BW_RCX_HEADER_0) {
                p->hdr_match = 1u;
            } else if (p->hdr_match == 1u && b == BW_RCX_HEADER_1) {
                p->hdr_match = 2u;
            } else if (p->hdr_match == 2u && b == BW_RCX_HEADER_2) {
                p->wire[0] = BW_RCX_HEADER_0;
                p->wire[1] = BW_RCX_HEADER_1;
                p->wire[2] = BW_RCX_HEADER_2;
                p->pos = 3u;
                p->in_frame = true;
                p->hdr_match = 0u;
            } else {
                p->hdr_match = (b == BW_RCX_HEADER_0) ? 1u : 0u;
            }
            continue;
        }

        /*
         * Detect a back-to-back new header `55 FF 00` inside an active stream:
         * Note that inside a valid RCX frame, `55` is ALWAYS followed by `AA`
         * (its complement), NEVER `FF`. Therefore `55 FF 00` can never appear
         * inside valid complemented payload bytes!
         */
        if (p->pos < BW_RCX_MAX_WIRE) {
            p->wire[p->pos++] = b;
        } else {
            p->frames_err++;
            p->in_frame = false;
            p->pos = 0u;
            p->hdr_match = (b == BW_RCX_HEADER_0) ? 1u : 0u;
            continue;
        }

        if (p->pos >= 6u &&
            p->wire[p->pos - 3u] == BW_RCX_HEADER_0 &&
            p->wire[p->pos - 2u] == BW_RCX_HEADER_1 &&
            p->wire[p->pos - 1u] == BW_RCX_HEADER_2) {
            /* Emit the previous frame up to (p->pos - 3), then start new frame. */
            size_t prev_len = p->pos - 3u;
            if (bw_rcx_validate_wire(p->wire, prev_len) == BW_OK) {
                p->frames_ok++;
                if (cb) {
                    cb(p->wire, prev_len, ctx);
                }
                emitted++;
            } else {
                p->frames_err++;
            }
            p->wire[0] = BW_RCX_HEADER_0;
            p->wire[1] = BW_RCX_HEADER_1;
            p->wire[2] = BW_RCX_HEADER_2;
            p->pos = 3u;
            p->in_frame = true;
        }
    }
    return emitted;
}

void bw_rcx_echo_init(bw_rcx_echo_filter_t *f, bool enabled) {
    if (!f) {
        return;
    }
    memset(f, 0, sizeof(*f));
    f->enabled = enabled;
}

void bw_rcx_echo_reset(bw_rcx_echo_filter_t *f) {
    if (!f) {
        return;
    }
    f->head = 0u;
    f->count = 0u;
}

void bw_rcx_echo_record_tx(bw_rcx_echo_filter_t *f, const uint8_t *data, size_t len) {
    if (!f || !f->enabled || !data) {
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        if (f->count == BW_RCX_ECHO_CAP) {
            /* Drop oldest expected echo byte on overflow. */
            f->head = (f->head + 1u) % BW_RCX_ECHO_CAP;
            f->count--;
        }
        size_t tail = (f->head + f->count) % BW_RCX_ECHO_CAP;
        f->queue[tail] = data[i];
        f->count++;
    }
}

size_t bw_rcx_echo_filter_rx(bw_rcx_echo_filter_t *f,
                             const uint8_t *in,
                             size_t in_len,
                             uint8_t *out,
                             size_t out_cap) {
    if (!in || !out || out_cap == 0u) {
        return 0u;
    }
    size_t written = 0u;
    for (size_t i = 0; i < in_len; ++i) {
        uint8_t b = in[i];
        if (f && f->enabled && f->count > 0u) {
            if (f->queue[f->head] == b) {
                f->head = (f->head + 1u) % BW_RCX_ECHO_CAP;
                f->count--;
                f->echoed_dropped++;
                continue;
            }
            /* Mismatch: IR echo ended or was lost; flush stale queue and forward byte. */
            f->head = 0u;
            f->count = 0u;
        }
        if (written < out_cap) {
            out[written++] = b;
        }
    }
    return written;
}
