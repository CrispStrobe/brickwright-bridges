/*
 * bw_bridge_pf.h — Portable LEGO Power Functions (PF) RC Protocol v1.20
 * 38 kHz IR encoder/decoder & RMT pulse timing generator.
 *
 * Also compatible with PF-IR third-party receivers (CaDA, Mould King PF-IR).
 *
 * Wire format (LEGO Power Functions RC v1.20, 16-bit word, MSB first):
 *   N1 (bits 15..12):
 *     Escape = 0: [Toggle, 0, Ch1, Ch0]
 *     Escape = 1: [Addr,   1, Ch1, Ch0]  (Combo PWM)
 *   N2 (bits 11..8):
 *     Escape = 0: [Addr, M2, M1, M0]
 *     Escape = 1: [OutB_PWM3..0]
 *   N3 (bits 7..4):
 *     Escape = 0: [Data3..0]
 *     Escape = 1: [OutA_PWM3..0]
 *   N4 (bits 3..0):
 *     LRC = 0xF ^ N1 ^ N2 ^ N3
 *
 * BLE GATT envelope used by Brickwright ESP32 IR bridges:
 *   [0xA5, repeat_count (1..5, 0=default 5), word_hi, word_lo]  (4 bytes)
 *
 * 38 kHz IR Pulse Timing (1 carrier cycle = 1/38000 s ~= 26.316 us):
 *   Mark:       6 cycles =  158 us
 *   Start/Stop: 6-cycle mark (158 us) + 39-cycle space (1026 us) = 1184 us
 *   Bit '0':    6-cycle mark (158 us) + 10-cycle space ( 263 us) =  421 us
 *   Bit '1':    6-cycle mark (158 us) + 21-cycle space ( 553 us) =  711 us
 */
#ifndef BW_BRIDGE_PF_H
#define BW_BRIDGE_PF_H

#include "bw_bridge_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* BLE envelope magic byte for PF IR commands (never collides with RCX 0x55 FF 00). */
#define BW_PF_BLE_MAGIC 0xA5u
#define BW_PF_BLE_FRAME_LEN 4u

/* Standard PF IR repeat count per LEGO RC v1.20 spec. */
#define BW_PF_DEFAULT_REPEATS 5u
#define BW_PF_MAX_REPEATS     5u

/* 1 Start + 16 Data bits + 1 Stop = 18 mark/space pairs. */
#define BW_PF_PULSE_COUNT 18u

/* Nominal 38 kHz timing in microseconds. */
#define BW_PF_MARK_US        158u
#define BW_PF_START_SPACE_US 1026u
#define BW_PF_LOW_SPACE_US   263u
#define BW_PF_HIGH_SPACE_US  553u
#define BW_PF_STOP_SPACE_US  1026u

/* PF Escape = 0 mode values (M2..M0 in N2). */
typedef enum {
    BW_PF_MODE_EXTENDED       = 0x0,
    BW_PF_MODE_COMBO_DIRECT   = 0x1,
    BW_PF_MODE_SINGLE_PWM_A   = 0x4,
    BW_PF_MODE_SINGLE_PWM_B   = 0x5,
    BW_PF_MODE_SINGLE_CST_A   = 0x6,
    BW_PF_MODE_SINGLE_CST_B   = 0x7
} bw_pf_mode_t;

/* Output selector for Single Output modes. */
typedef enum {
    BW_PF_OUT_RED  = 0, /* Output A */
    BW_PF_OUT_BLUE = 1  /* Output B */
} bw_pf_output_t;

/* Combo Direct 2-bit output commands. */
typedef enum {
    BW_PF_DIRECT_FLOAT = 0x0,
    BW_PF_DIRECT_FWD   = 0x1,
    BW_PF_DIRECT_REV   = 0x2,
    BW_PF_DIRECT_BRAKE = 0x3
} bw_pf_direct_t;

/* 4-bit PWM levels (Single Output PWM & Combo PWM). */
typedef enum {
    BW_PF_PWM_FLOAT     = 0x0,
    BW_PF_PWM_FWD_1     = 0x1,
    BW_PF_PWM_FWD_2     = 0x2,
    BW_PF_PWM_FWD_3     = 0x3,
    BW_PF_PWM_FWD_4     = 0x4,
    BW_PF_PWM_FWD_5     = 0x5,
    BW_PF_PWM_FWD_6     = 0x6,
    BW_PF_PWM_FWD_7     = 0x7,
    BW_PF_PWM_BRAKE     = 0x8,
    BW_PF_PWM_REV_7     = 0x9,
    BW_PF_PWM_REV_6     = 0xA,
    BW_PF_PWM_REV_5     = 0xB,
    BW_PF_PWM_REV_4     = 0xC,
    BW_PF_PWM_REV_3     = 0xD,
    BW_PF_PWM_REV_2     = 0xE,
    BW_PF_PWM_REV_1     = 0xF
} bw_pf_pwm_t;

typedef struct {
    uint16_t mark_us;
    uint16_t space_us;
} bw_pf_pulse_t;

typedef struct {
    uint8_t channel;    /* 0..3 (PF channels 1..4) */
    bool    escape;     /* true = Combo PWM, false = N2 mode */
    bool    toggle;     /* valid when escape == false */
    bool    address;    /* extra address bit (0 default) */
    uint8_t mode;       /* N2 low 3 bits when escape == false */
    uint8_t data;       /* N3 when escape == false */
    uint8_t pwm_a;      /* Output A PWM when escape == true */
    uint8_t pwm_b;      /* Output B PWM when escape == true */
    uint8_t lrc;        /* 4-bit LRC nibble */
} bw_pf_decoded_t;

/* Compute 4-bit LRC XOR checksum: 0xF ^ n1 ^ n2 ^ n3. */
uint8_t bw_pf_lrc(uint8_t n1, uint8_t n2, uint8_t n3);

/* Assemble 16-bit PF word from nibbles n1, n2, n3 (auto-computes LRC). */
uint16_t bw_pf_pack(uint8_t n1, uint8_t n2, uint8_t n3);

/* Verify LRC checksum of a 16-bit PF word. */
bool bw_pf_verify_lrc(uint16_t word);

/* High-level PF encoders (channel 0..3 for PF channels 1..4). */
uint16_t bw_pf_encode_combo_direct(uint8_t channel, bool toggle,
                                   bw_pf_direct_t out_a, bw_pf_direct_t out_b);
uint16_t bw_pf_encode_single_pwm(uint8_t channel, bool toggle,
                                 bw_pf_output_t output, bw_pf_pwm_t pwm);
uint16_t bw_pf_encode_single_cst(uint8_t channel, bool toggle,
                                 bw_pf_output_t output, uint8_t cst_cmd);
uint16_t bw_pf_encode_combo_pwm(uint8_t channel, bool address,
                                bw_pf_pwm_t pwm_a, bw_pf_pwm_t pwm_b);
uint16_t bw_pf_encode_extended(uint8_t channel, bool toggle, uint8_t ext_cmd);

/* Decode & validate a 16-bit PF word into structured fields. */
bw_status_t bw_pf_decode(uint16_t word, bw_pf_decoded_t *out);

/*
 * Generate the 18 mark/space 38 kHz RMT timing pairs (Start + 16 MSB-first bits + Stop).
 */
bw_status_t bw_pf_encode_pulses(uint16_t word, bw_pf_pulse_t out_pulses[BW_PF_PULSE_COUNT]);

/*
 * Decode 18 mark/space timing pairs back into a validated 16-bit PF word.
 */
bw_status_t bw_pf_decode_pulses(const bw_pf_pulse_t pulses[BW_PF_PULSE_COUNT], uint16_t *out_word);

/*
 * Return inter-frame repeat delay in milliseconds per LEGO PF RC v1.20 spec
 * for `channel` (0..3) and `frame_index` (0..4):
 *   0: initial delay = (4 - ch) * 16 ms
 *   1, 2: 5 * 16 ms = 80 ms
 *   3, 4: (6 + 2 * ch) * 16 ms
 */
uint16_t bw_pf_repeat_delay_ms(uint8_t channel, uint8_t frame_index);

/*
 * Streaming BLE RX parser for 4-byte PF envelopes: [0xA5, repeats, hi, lo].
 */
typedef struct {
    uint8_t  buf[BW_PF_BLE_FRAME_LEN];
    size_t   pos;
    uint32_t frames_ok;
    uint32_t frames_err;
} bw_pf_parser_t;

void bw_pf_parser_init(bw_pf_parser_t *p);

bw_status_t bw_pf_encode_ble_frame(uint16_t word,
                                   uint8_t repeats,
                                   uint8_t out_buf[BW_PF_BLE_FRAME_LEN]);

bw_status_t bw_pf_validate_ble_frame(const uint8_t *frame, size_t len);

int bw_pf_parser_feed(bw_pf_parser_t *p,
                      const uint8_t *data,
                      size_t len,
                      bw_frame_cb_t cb,
                      void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* BW_BRIDGE_PF_H */
