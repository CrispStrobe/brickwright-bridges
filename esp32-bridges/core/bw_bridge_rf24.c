/*
 * bw_bridge_rf24.c — Portable 2.4 GHz Brick Receiver Codec (Mould King 4.0/6.0
 * BLE-Advertising RF + XN297/BK2425/nRF24L01+ 2.4 GHz GFSK framing).
 */
#include "bw_bridge_rf24.h"

#include <string.h>

/* Standard Mould King 2.4 GHz RF address bytes (reversed on wire). */
static const uint8_t BW_MK_RF_ADDR[5] = { 0xC1u, 0xC2u, 0xC3u, 0xC4u, 0xC5u };

/* Standard 32-byte XN297 whitening sequence (7-bit LFSR x^7 + x^4 + 1, seed 0x7F). */
static const uint8_t BW_XN297_SCRAMBLE[32] = {
    0xE3u, 0xB1u, 0x4Bu, 0xEAu, 0x85u, 0xBCu, 0xE5u, 0x66u,
    0x0Du, 0xAEu, 0x8Cu, 0x88u, 0x12u, 0x69u, 0xEEu, 0x1Fu,
    0xC7u, 0x62u, 0x97u, 0xD5u, 0x0Bu, 0x79u, 0xCAu, 0xCCu,
    0x1Bu, 0x5Du, 0x19u, 0x10u, 0x24u, 0xD3u, 0xDCu, 0x3Fu
};

/* XN297 CRC-16 XOR-out constant per payload length (standard XN297 silicon quirk). */
#define BW_XN297_CRC_XOROUT 0x9BA7u

uint8_t bw_rf24_bitrev8(uint8_t b) {
    b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
    b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
    b = (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
    return b;
}

uint16_t bw_rf24_crc16(const uint8_t *data, size_t len, uint16_t init) {
    uint16_t crc = init;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/* 7-bit BLE / 2.4 GHz LFSR whitening (poly x^7 + x^4 + 1). */
static void bw_lfsr_whiten(uint8_t *buf, size_t len, uint8_t seed, size_t skip_bytes) {
    uint8_t lfsr = (uint8_t)(seed & 0x7Fu);
    for (size_t i = 0; i < skip_bytes + len; ++i) {
        uint8_t mask = 0u;
        for (int bit = 0; bit < 8; ++bit) {
            uint8_t out_bit = (uint8_t)((lfsr >> 6) & 1u);
            mask |= (uint8_t)(out_bit << (7 - bit));
            lfsr = (uint8_t)((lfsr << 1) & 0x7Fu);
            if (out_bit) {
                lfsr ^= 0x11u;
            }
        }
        if (i >= skip_bytes) {
            buf[i - skip_bytes] ^= mask;
        }
    }
}

static uint8_t mk_speed_nibble(int8_t speed) {
    if (speed > 7) {
        speed = 7;
    } else if (speed < -7) {
        speed = -7;
    }
    if (speed == 0) {
        return 0x08u; /* neutral */
    }
    if (speed > 0) {
        return (uint8_t)(0x08u + (uint8_t)speed); /* 0x09..0x0F forward */
    }
    return (uint8_t)(0x08u - (uint8_t)(-speed)); /* 0x07..0x01 reverse */
}

void bw_mk4_build_connect(uint8_t out_telegram[8]) {
    static const uint8_t k_mk4_conn[8] = {
        0xADu, 0x7Bu, 0xA7u, 0x80u, 0x80u, 0x80u, 0x4Fu, 0x52u
    };
    memcpy(out_telegram, k_mk4_conn, 8u);
}

void bw_mk4_build_channels(const int8_t speeds[4], uint8_t out_telegram[8]) {
    out_telegram[0] = 0x7Du;
    out_telegram[1] = 0x7Bu;
    out_telegram[2] = 0xA7u;
    out_telegram[3] = (uint8_t)((mk_speed_nibble(speeds[0]) << 4) | mk_speed_nibble(speeds[1]));
    out_telegram[4] = (uint8_t)((mk_speed_nibble(speeds[2]) << 4) | mk_speed_nibble(speeds[3]));
    out_telegram[5] = 0x80u;
    out_telegram[6] = 0x80u;
    out_telegram[7] = 0x80u;
}

void bw_mk6_build_connect(uint8_t out_telegram[10]) {
    static const uint8_t k_mk6_conn[10] = {
        0x6Du, 0x7Bu, 0xA7u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x92u
    };
    memcpy(out_telegram, k_mk6_conn, 10u);
}

void bw_mk6_build_channels(uint8_t module, const int8_t speeds[6], uint8_t out_telegram[10]) {
    static const uint8_t k_mod_hdr[3] = { 0x61u, 0x62u, 0x63u };
    out_telegram[0] = k_mod_hdr[module % 3u];
    out_telegram[1] = 0x7Bu;
    out_telegram[2] = 0xA7u;
    for (int i = 0; i < 6; ++i) {
        int8_t s = speeds[i];
        if (s > 7) {
            s = 7;
        } else if (s < -7) {
            s = -7;
        }
        /* Map -7..+7 to 0x10..0xF0 centered at 0x80. */
        out_telegram[3 + i] = (uint8_t)(0x80 + (int)s * 16);
    }
    out_telegram[9] = 0x00u;
}

bw_status_t bw_mk_wrap_rf_payload(const uint8_t *telegram,
                                  size_t telegram_len,
                                  uint8_t out_payload[BW_MK_ADV_DATA_LEN]) {
    if (!telegram || !out_payload) {
        return BW_ERR_INVALID_ARG;
    }
    if (telegram_len == 0u || telegram_len > 15u) {
        return BW_ERR_BAD_FRAME;
    }

    /*
     * Inner RF frame layout (24 bytes):
     *   [0..1]   : 2-byte BLE/RF preamble padding (0xAA, 0x55)
     *   [2..6]   : 5-byte reversed RF address (C1 C2 C3 C4 C5)
     *   [7..7+N-1]: telegram bytes (bit-reversed)
     *   [7+N..8+N]: CRC-16/CCITT over addr + telegram
     *   [rest]   : 0x00 padding
     * Then apply RF whitening (seed 0x3F) + BLE Ch37 de-whitening (seed 0x25).
     */
    memset(out_payload, 0, BW_MK_ADV_DATA_LEN);
    out_payload[0] = 0xAAu;
    out_payload[1] = 0x55u;

    uint8_t crc_input[5u + 15u];
    for (size_t i = 0; i < 5u; ++i) {
        uint8_t rev = bw_rf24_bitrev8(BW_MK_RF_ADDR[4u - i]);
        out_payload[2u + i] = rev;
        crc_input[i] = rev;
    }
    for (size_t i = 0; i < telegram_len; ++i) {
        uint8_t rev = bw_rf24_bitrev8(telegram[i]);
        out_payload[7u + i] = rev;
        crc_input[5u + i] = rev;
    }

    uint16_t crc = bw_rf24_crc16(crc_input, 5u + telegram_len, 0xFFFFu);
    out_payload[7u + telegram_len] = (uint8_t)((crc >> 8) & 0xFFu);
    out_payload[8u + telegram_len] = (uint8_t)(crc & 0xFFu);

    /* Apply RF whitening (seed 0x3F) on payload+CRC, then BLE Ch37 (seed 0x25) over all 24B. */
    bw_lfsr_whiten(out_payload + 2u, 5u + telegram_len + 2u, 0x3Fu, 0u);
    bw_lfsr_whiten(out_payload, BW_MK_ADV_DATA_LEN, 0x25u, 15u);
    return BW_OK;
}

bw_status_t bw_mk_build_ble_adv(const uint8_t *telegram,
                                size_t telegram_len,
                                uint8_t out_adv[BW_MK_ADV_STRUCT_LEN]) {
    if (!out_adv) {
        return BW_ERR_INVALID_ARG;
    }
    out_adv[0] = (uint8_t)(BW_MK_ADV_STRUCT_LEN - 1u); /* AD length = 27 */
    out_adv[1] = 0xFFu;                                /* AD Type: Manufacturer Specific Data */
    out_adv[2] = (uint8_t)(BW_MK_COMPANY_ID & 0xFFu);  /* 0xF0 */
    out_adv[3] = (uint8_t)((BW_MK_COMPANY_ID >> 8) & 0xFFu); /* 0xFF */
    return bw_mk_wrap_rf_payload(telegram, telegram_len, out_adv + 4u);
}

bw_status_t bw_xn297_encode_packet(const uint8_t addr[BW_XN297_ADDR_LEN],
                                   const uint8_t *payload,
                                   size_t payload_len,
                                   uint8_t *out_pkt,
                                   size_t out_cap,
                                   size_t *out_len) {
    if (!addr || !payload || !out_pkt || !out_len) {
        return BW_ERR_INVALID_ARG;
    }
    if (payload_len == 0u || payload_len > BW_XN297_MAX_PAYLOAD) {
        return BW_ERR_BAD_FRAME;
    }
    size_t total = BW_XN297_ADDR_LEN + payload_len + 2u;
    if (total > out_cap || total > sizeof(BW_XN297_SCRAMBLE)) {
        return BW_ERR_OVERFLOW;
    }

    /* Address is sent reversed + bit-reversed + whitened. */
    for (size_t i = 0; i < BW_XN297_ADDR_LEN; ++i) {
        out_pkt[i] = (uint8_t)(bw_rf24_bitrev8(addr[BW_XN297_ADDR_LEN - 1u - i]) ^
                               BW_XN297_SCRAMBLE[i]);
    }
    /* Payload bytes are bit-reversed + whitened. */
    for (size_t i = 0; i < payload_len; ++i) {
        out_pkt[BW_XN297_ADDR_LEN + i] =
            (uint8_t)(bw_rf24_bitrev8(payload[i]) ^ BW_XN297_SCRAMBLE[BW_XN297_ADDR_LEN + i]);
    }

    /* CRC-16 computed over whitened address + payload, XORed with XN297 constant. */
    uint16_t crc = (uint16_t)(bw_rf24_crc16(out_pkt, BW_XN297_ADDR_LEN + payload_len, 0xFFFFu) ^
                              BW_XN297_CRC_XOROUT);
    out_pkt[BW_XN297_ADDR_LEN + payload_len] = (uint8_t)((crc >> 8) & 0xFFu);
    out_pkt[BW_XN297_ADDR_LEN + payload_len + 1u] = (uint8_t)(crc & 0xFFu);

    *out_len = total;
    return BW_OK;
}

bw_status_t bw_xn297_decode_packet(const uint8_t *pkt,
                                   size_t pkt_len,
                                   uint8_t out_addr[BW_XN297_ADDR_LEN],
                                   uint8_t *out_payload,
                                   size_t out_cap,
                                   size_t *out_payload_len) {
    if (!pkt || !out_addr || !out_payload || !out_payload_len) {
        return BW_ERR_INVALID_ARG;
    }
    if (pkt_len <= BW_XN297_ADDR_LEN + 2u || pkt_len > sizeof(BW_XN297_SCRAMBLE)) {
        return BW_ERR_BAD_FRAME;
    }
    size_t payload_len = pkt_len - BW_XN297_ADDR_LEN - 2u;
    if (payload_len > out_cap) {
        return BW_ERR_OVERFLOW;
    }

    uint16_t expected_crc =
        (uint16_t)(bw_rf24_crc16(pkt, BW_XN297_ADDR_LEN + payload_len, 0xFFFFu) ^
                   BW_XN297_CRC_XOROUT);
    uint16_t got_crc =
        (uint16_t)(((uint16_t)pkt[BW_XN297_ADDR_LEN + payload_len] << 8) |
                   (uint16_t)pkt[BW_XN297_ADDR_LEN + payload_len + 1u]);
    if (expected_crc != got_crc) {
        return BW_ERR_CHECKSUM;
    }

    for (size_t i = 0; i < BW_XN297_ADDR_LEN; ++i) {
        out_addr[BW_XN297_ADDR_LEN - 1u - i] =
            bw_rf24_bitrev8((uint8_t)(pkt[i] ^ BW_XN297_SCRAMBLE[i]));
    }
    for (size_t i = 0; i < payload_len; ++i) {
        out_payload[i] =
            bw_rf24_bitrev8((uint8_t)(pkt[BW_XN297_ADDR_LEN + i] ^
                                      BW_XN297_SCRAMBLE[BW_XN297_ADDR_LEN + i]));
    }
    *out_payload_len = payload_len;
    return BW_OK;
}

void bw_rf24_parser_init(bw_rf24_parser_t *p) {
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
}

bw_status_t bw_rf24_encode_ble_frame(bw_rf24_subcmd_t subcmd,
                                     const uint8_t *payload,
                                     size_t payload_len,
                                     uint8_t *out_buf,
                                     size_t out_cap,
                                     size_t *out_len) {
    if (!out_buf || !out_len || (!payload && payload_len > 0u)) {
        return BW_ERR_INVALID_ARG;
    }
    if (payload_len > BW_RF24_MAX_PAYLOAD) {
        return BW_ERR_BAD_FRAME;
    }
    size_t total = 3u + payload_len;
    if (total > out_cap) {
        return BW_ERR_OVERFLOW;
    }
    out_buf[0] = BW_RF24_BLE_MAGIC;
    out_buf[1] = (uint8_t)subcmd;
    out_buf[2] = (uint8_t)payload_len;
    if (payload_len > 0u) {
        memcpy(out_buf + 3u, payload, payload_len);
    }
    *out_len = total;
    return BW_OK;
}

int bw_rf24_parser_feed(bw_rf24_parser_t *p,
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
        if (p->pos == 0u) {
            if (b != BW_RF24_BLE_MAGIC) {
                p->frames_err++;
                continue;
            }
            p->buf[p->pos++] = b;
            continue;
        }
        p->buf[p->pos++] = b;
        if (p->pos == 3u) {
            size_t plen = p->buf[2];
            if (plen > BW_RF24_MAX_PAYLOAD) {
                p->frames_err++;
                p->pos = 0u;
                p->expected_total = 0u;
                continue;
            }
            p->expected_total = 3u + plen;
        }
        if (p->expected_total > 0u && p->pos == p->expected_total) {
            p->frames_ok++;
            if (cb) {
                cb(p->buf, p->pos, ctx);
            }
            emitted++;
            p->pos = 0u;
            p->expected_total = 0u;
        }
    }
    return emitted;
}
