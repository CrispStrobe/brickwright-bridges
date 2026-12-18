/*
 * bw_bridge_pf.c — Portable LEGO Power Functions (PF) RC Protocol v1.20
 * 38 kHz IR encoder/decoder & RMT pulse timing generator.
 */
#include "bw_bridge_pf.h"

#include <string.h>

uint8_t bw_pf_lrc(uint8_t n1, uint8_t n2, uint8_t n3) {
    return (uint8_t)((0x0Fu ^ (n1 & 0x0Fu) ^ (n2 & 0x0Fu) ^ (n3 & 0x0Fu)) & 0x0Fu);
}

uint16_t bw_pf_pack(uint8_t n1, uint8_t n2, uint8_t n3) {
    n1 &= 0x0Fu;
    n2 &= 0x0Fu;
    n3 &= 0x0Fu;
    uint8_t lrc = bw_pf_lrc(n1, n2, n3);
    return (uint16_t)(((uint16_t)n1 << 12) | ((uint16_t)n2 << 8) | ((uint16_t)n3 << 4) | lrc);
}

bool bw_pf_verify_lrc(uint16_t word) {
    uint8_t n1 = (uint8_t)((word >> 12) & 0x0Fu);
    uint8_t n2 = (uint8_t)((word >> 8) & 0x0Fu);
    uint8_t n3 = (uint8_t)((word >> 4) & 0x0Fu);
    uint8_t n4 = (uint8_t)(word & 0x0Fu);
    return n4 == bw_pf_lrc(n1, n2, n3);
}

uint16_t bw_pf_encode_combo_direct(uint8_t channel, bool toggle,
                                   bw_pf_direct_t out_a, bw_pf_direct_t out_b) {
    uint8_t n1 = (uint8_t)((toggle ? 0x08u : 0x00u) | (channel & 0x03u));
    uint8_t n2 = (uint8_t)BW_PF_MODE_COMBO_DIRECT;
    uint8_t n3 = (uint8_t)((((uint8_t)out_b & 0x03u) << 2) | ((uint8_t)out_a & 0x03u));
    return bw_pf_pack(n1, n2, n3);
}

uint16_t bw_pf_encode_single_pwm(uint8_t channel, bool toggle,
                                 bw_pf_output_t output, bw_pf_pwm_t pwm) {
    uint8_t n1 = (uint8_t)((toggle ? 0x08u : 0x00u) | (channel & 0x03u));
    uint8_t n2 = (output == BW_PF_OUT_BLUE) ? (uint8_t)BW_PF_MODE_SINGLE_PWM_B
                                            : (uint8_t)BW_PF_MODE_SINGLE_PWM_A;
    uint8_t n3 = (uint8_t)pwm & 0x0Fu;
    return bw_pf_pack(n1, n2, n3);
}

uint16_t bw_pf_encode_single_cst(uint8_t channel, bool toggle,
                                 bw_pf_output_t output, uint8_t cst_cmd) {
    uint8_t n1 = (uint8_t)((toggle ? 0x08u : 0x00u) | (channel & 0x03u));
    uint8_t n2 = (output == BW_PF_OUT_BLUE) ? (uint8_t)BW_PF_MODE_SINGLE_CST_B
                                            : (uint8_t)BW_PF_MODE_SINGLE_CST_A;
    uint8_t n3 = cst_cmd & 0x0Fu;
    return bw_pf_pack(n1, n2, n3);
}

uint16_t bw_pf_encode_combo_pwm(uint8_t channel, bool address,
                                bw_pf_pwm_t pwm_a, bw_pf_pwm_t pwm_b) {
    /* Escape = 1 (bit 2 of N1), Address = bit 3 of N1, Channel = bits 1..0. */
    uint8_t n1 = (uint8_t)((address ? 0x08u : 0x00u) | 0x04u | (channel & 0x03u));
    uint8_t n2 = (uint8_t)pwm_b & 0x0Fu;
    uint8_t n3 = (uint8_t)pwm_a & 0x0Fu;
    return bw_pf_pack(n1, n2, n3);
}

uint16_t bw_pf_encode_extended(uint8_t channel, bool toggle, uint8_t ext_cmd) {
    uint8_t n1 = (uint8_t)((toggle ? 0x08u : 0x00u) | (channel & 0x03u));
    uint8_t n2 = (uint8_t)BW_PF_MODE_EXTENDED;
    uint8_t n3 = ext_cmd & 0x0Fu;
    return bw_pf_pack(n1, n2, n3);
}

bw_status_t bw_pf_decode(uint16_t word, bw_pf_decoded_t *out) {
    if (!out) {
        return BW_ERR_INVALID_ARG;
    }
    if (!bw_pf_verify_lrc(word)) {
        return BW_ERR_CHECKSUM;
    }
    memset(out, 0, sizeof(*out));
    uint8_t n1 = (uint8_t)((word >> 12) & 0x0Fu);
    uint8_t n2 = (uint8_t)((word >> 8) & 0x0Fu);
    uint8_t n3 = (uint8_t)((word >> 4) & 0x0Fu);
    uint8_t n4 = (uint8_t)(word & 0x0Fu);

    out->channel = (uint8_t)(n1 & 0x03u);
    out->escape = (n1 & 0x04u) != 0u;
    out->lrc = n4;

    if (out->escape) {
        out->address = (n1 & 0x08u) != 0u;
        out->pwm_b = n2;
        out->pwm_a = n3;
    } else {
        out->toggle = (n1 & 0x08u) != 0u;
        out->address = (n2 & 0x08u) != 0u;
        out->mode = (uint8_t)(n2 & 0x07u);
        out->data = n3;
    }
    return BW_OK;
}

bw_status_t bw_pf_encode_pulses(uint16_t word, bw_pf_pulse_t out_pulses[BW_PF_PULSE_COUNT]) {
    if (!out_pulses) {
        return BW_ERR_INVALID_ARG;
    }
    if (!bw_pf_verify_lrc(word)) {
        return BW_ERR_CHECKSUM;
    }

    /* Start bit */
    out_pulses[0].mark_us = BW_PF_MARK_US;
    out_pulses[0].space_us = BW_PF_START_SPACE_US;

    /* 16 data bits, MSB first */
    for (size_t i = 0; i < 16u; ++i) {
        bool bit = ((word >> (15u - i)) & 1u) != 0u;
        out_pulses[1u + i].mark_us = BW_PF_MARK_US;
        out_pulses[1u + i].space_us = bit ? BW_PF_HIGH_SPACE_US : BW_PF_LOW_SPACE_US;
    }

    /* Stop bit */
    out_pulses[17].mark_us = BW_PF_MARK_US;
    out_pulses[17].space_us = BW_PF_STOP_SPACE_US;
    return BW_OK;
}

static bool pulse_in_range(uint16_t val, uint16_t nominal, uint16_t tol) {
    return val + tol >= nominal && val <= nominal + tol;
}

bw_status_t bw_pf_decode_pulses(const bw_pf_pulse_t pulses[BW_PF_PULSE_COUNT], uint16_t *out_word) {
    if (!pulses || !out_word) {
        return BW_ERR_INVALID_ARG;
    }
    /* Tolerance +-110 us (~4 carrier cycles, matching Vishay TSOP output pulse tolerance). */
    const uint16_t mark_tol = 90u;
    const uint16_t space_tol = 130u;

    if (!pulse_in_range(pulses[0].mark_us, BW_PF_MARK_US, mark_tol) ||
        !pulse_in_range(pulses[0].space_us, BW_PF_START_SPACE_US, space_tol)) {
        return BW_ERR_BAD_FRAME;
    }

    uint16_t word = 0u;
    for (size_t i = 0; i < 16u; ++i) {
        if (!pulse_in_range(pulses[1u + i].mark_us, BW_PF_MARK_US, mark_tol)) {
            return BW_ERR_BAD_FRAME;
        }
        uint16_t sp = pulses[1u + i].space_us;
        word <<= 1;
        if (pulse_in_range(sp, BW_PF_HIGH_SPACE_US, space_tol)) {
            word |= 1u;
        } else if (!pulse_in_range(sp, BW_PF_LOW_SPACE_US, space_tol)) {
            return BW_ERR_BAD_FRAME;
        }
    }

    if (!pulse_in_range(pulses[17].mark_us, BW_PF_MARK_US, mark_tol) ||
        !pulse_in_range(pulses[17].space_us, BW_PF_STOP_SPACE_US, space_tol)) {
        return BW_ERR_BAD_FRAME;
    }

    if (!bw_pf_verify_lrc(word)) {
        return BW_ERR_CHECKSUM;
    }
    *out_word = word;
    return BW_OK;
}

uint16_t bw_pf_repeat_delay_ms(uint8_t channel, uint8_t frame_index) {
    uint8_t ch = channel & 0x03u;
    const uint16_t tm = 16u;
    if (frame_index == 0u) {
        return (uint16_t)((4u - ch) * tm);
    }
    if (frame_index == 1u || frame_index == 2u) {
        return (uint16_t)(5u * tm);
    }
    return (uint16_t)((6u + 2u * ch) * tm);
}

void bw_pf_parser_init(bw_pf_parser_t *p) {
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
}

bw_status_t bw_pf_encode_ble_frame(uint16_t word,
                                   uint8_t repeats,
                                   uint8_t out_buf[BW_PF_BLE_FRAME_LEN]) {
    if (!out_buf) {
        return BW_ERR_INVALID_ARG;
    }
    if (!bw_pf_verify_lrc(word)) {
        return BW_ERR_CHECKSUM;
    }
    if (repeats == 0u || repeats > BW_PF_MAX_REPEATS) {
        repeats = BW_PF_DEFAULT_REPEATS;
    }
    out_buf[0] = BW_PF_BLE_MAGIC;
    out_buf[1] = repeats;
    out_buf[2] = (uint8_t)((word >> 8) & 0xFFu);
    out_buf[3] = (uint8_t)(word & 0xFFu);
    return BW_OK;
}

bw_status_t bw_pf_validate_ble_frame(const uint8_t *frame, size_t len) {
    if (!frame || len != BW_PF_BLE_FRAME_LEN) {
        return BW_ERR_BAD_FRAME;
    }
    if (frame[0] != BW_PF_BLE_MAGIC) {
        return BW_ERR_BAD_FRAME;
    }
    uint16_t word = ((uint16_t)frame[2] << 8) | (uint16_t)frame[3];
    if (!bw_pf_verify_lrc(word)) {
        return BW_ERR_CHECKSUM;
    }
    return BW_OK;
}

int bw_pf_parser_feed(bw_pf_parser_t *p,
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
            if (b != BW_PF_BLE_MAGIC) {
                p->frames_err++;
                continue;
            }
            p->buf[p->pos++] = b;
            continue;
        }
        p->buf[p->pos++] = b;
        if (p->pos == BW_PF_BLE_FRAME_LEN) {
            if (bw_pf_validate_ble_frame(p->buf, BW_PF_BLE_FRAME_LEN) == BW_OK) {
                p->frames_ok++;
                if (cb) {
                    cb(p->buf, BW_PF_BLE_FRAME_LEN, ctx);
                }
                emitted++;
            } else {
                p->frames_err++;
            }
            p->pos = 0u;
        }
    }
    return emitted;
}
