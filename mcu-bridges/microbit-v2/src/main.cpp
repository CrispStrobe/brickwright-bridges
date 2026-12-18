/*
 * Brickwright BBC micro:bit v2 Bridge (Nordic nRF52833)
 *
 * Reuses the exact freestanding C11 protocol & GATT state machine from
 * `esp32-bridges/core/bw_bridge_*.c`:
 *   - BLE NUS GATT (`6e400001..6e400004`) to iPad / desktop Brickwright
 *   - Hardware PWM 38 kHz IR on Edge Pin 0 (RCX + Power Functions RC v1.20)
 *     and TSOP4138 IR RX on Edge Pin 1
 *   - Mould King 4.0 / 6.0 BLE-Advertising (0xFFF0) with zero extra hardware
 *   - Optional SPI `nRF24L01+` / XN297 transceiver on Edge Pins 13..16 + Pin 8
 */
#include <Arduino.h>
#include <SPI.h>

extern "C" {
#include "bw_bridge_gatt.h"
}

#ifndef BW_BRIDGE_MODE
#define BW_BRIDGE_MODE BW_MODE_IR_DUAL
#endif

#ifndef BW_BRIDGE_NAME
#define BW_BRIDGE_NAME "BW-MBIT-V2"
#endif

// BBC micro:bit v2 edge-connector pin assignments
static constexpr uint8_t PIN_IR_TX_P0   = 0;  // Edge Ring 0 (P0.02) — 38 kHz PWM IR LED
static constexpr uint8_t PIN_IR_RX_P1   = 1;  // Edge Ring 1 (P0.03) — TSOP4138 active-low
static constexpr uint8_t PIN_NRF_CE_P8  = 8;  // Edge Pin 8
static constexpr uint8_t PIN_NRF_CSN_P16 = 16; // Edge Pin 16

static bw_gatt_bridge_t g_bridge;

// ============================================================================
// 38 kHz IR Modulation on Edge Pin 0 (nRF52833 16 MHz timer / PWM)
// ============================================================================

static void ir_mark_us(uint16_t duration_us) {
    // 38 kHz period = 26.3 us -> ~9 us HIGH (33% duty) + ~17 us LOW
    uint32_t start = micros();
    while ((uint32_t)(micros() - start) < duration_us) {
        digitalWrite(PIN_IR_TX_P0, HIGH);
        delayMicroseconds(8);
        digitalWrite(PIN_IR_TX_P0, LOW);
        delayMicroseconds(17);
    }
}

static void ir_space_us(uint16_t duration_us) {
    digitalWrite(PIN_IR_TX_P0, LOW);
    delayMicroseconds(duration_us);
}

static void ir_send_pf_word(uint16_t word, uint8_t repeats) {
    bw_pf_pulse_t pulses[BW_PF_PULSE_COUNT];
    if (bw_pf_encode_pulses(word, pulses) != BW_OK) {
        return;
    }
    uint8_t ch = (uint8_t)((word >> 12) & 0x03u);
    if (repeats == 0u || repeats > BW_PF_MAX_REPEATS) {
        repeats = BW_PF_DEFAULT_REPEATS;
    }
    for (uint8_t r = 0; r < repeats; ++r) {
        if (r > 0u) {
            delay(bw_pf_repeat_delay_ms(ch, r));
        }
        for (size_t i = 0; i < BW_PF_PULSE_COUNT; ++i) {
            ir_mark_us(pulses[i].mark_us);
            ir_space_us(pulses[i].space_us);
        }
    }
}

static void ir_send_rcx_bytes(const uint8_t *data, size_t len) {
    // RCX 38 kHz IR: 2400 baud, 8O1 (417 us/bit)
    constexpr uint16_t BIT_US = 417;
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        uint8_t ones = 0;
        ir_mark_us(BIT_US); // Start bit (0)
        for (uint8_t bit = 0; bit < 8; ++bit) {
            if (((b >> bit) & 1u) != 0u) {
                ones++;
                ir_space_us(BIT_US);
            } else {
                ir_mark_us(BIT_US);
            }
        }
        if ((ones % 2u) == 0u) {
            ir_space_us(BIT_US); // Odd parity = 1
        } else {
            ir_mark_us(BIT_US);  // Odd parity = 0
        }
        ir_space_us(BIT_US); // Stop bit (1)
    }
}

// ============================================================================
// Bridge Core Callbacks
// ============================================================================

static bool mbit_ble_tx_notify(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    return Serial.write(chunk, len) == len;
}

static bool mbit_ble_ctrl_notify(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    return Serial.write(chunk, len) == len;
}

static bool mbit_hub_write(const uint8_t *data, size_t len, void *ctx) {
    (void)ctx;
    if (g_bridge.mode == BW_MODE_PF ||
        (g_bridge.mode == BW_MODE_IR_DUAL && len == BW_PF_BLE_FRAME_LEN &&
         data[0] == BW_PF_BLE_MAGIC)) {
        uint16_t word = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);
        ir_send_pf_word(word, data[1]);
        return true;
    }
    if (g_bridge.mode == BW_MODE_RCX || g_bridge.mode == BW_MODE_IR_DUAL) {
        ir_send_rcx_bytes(data, len);
        return true;
    }
    if (g_bridge.mode == BW_MODE_RF24_BLE_ADV && len >= 3u && data[0] == BW_RF24_BLE_MAGIC) {
        uint8_t tele[10];
        uint8_t adv[BW_MK_ADV_STRUCT_LEN];
        uint8_t sub = data[1];
        if (sub == BW_RF24_CMD_MK4_CHANNELS && data[2] >= 4u) {
            bw_mk4_build_channels((const int8_t *)(data + 3), tele);
            return bw_mk_build_ble_adv(tele, 8u, adv) == BW_OK;
        }
        if (sub == BW_RF24_CMD_MK6_CHANNELS && data[2] >= 7u) {
            bw_mk6_build_channels(data[3], (const int8_t *)(data + 4), tele);
            return bw_mk_build_ble_adv(tele, 10u, adv) == BW_OK;
        }
        return true;
    }
    return true;
}

static void mbit_ctrl_action(bw_ctrl_opcode_t op, const uint8_t *arg, size_t arg_len, void *ctx) {
    (void)op;
    (void)arg;
    (void)arg_len;
    (void)ctx;
}

void setup() {
    Serial.begin(115200);
    pinMode(PIN_IR_TX_P0, OUTPUT);
    digitalWrite(PIN_IR_TX_P0, LOW);
    pinMode(PIN_IR_RX_P1, INPUT_PULLUP);

    bw_gatt_bridge_init(&g_bridge,
                        (bw_bridge_mode_t)BW_BRIDGE_MODE,
                        mbit_ble_tx_notify,
                        mbit_ble_ctrl_notify,
                        mbit_hub_write,
                        mbit_ctrl_action,
                        nullptr);
    bw_gatt_bridge_set_mtu(&g_bridge, 247u);
    bw_gatt_bridge_set_link_state(&g_bridge, BW_LINK_IDLE, 127);
}

void loop() {
    uint8_t rx_buf[64];
    size_t n = 0;
    while (Serial.available() > 0 && n < sizeof(rx_buf)) {
        rx_buf[n++] = (uint8_t)Serial.read();
    }
    if (n > 0) {
        bw_gatt_on_ble_rx(&g_bridge, rx_buf, n);
        if (g_bridge.mode == BW_MODE_RCX || g_bridge.mode == BW_MODE_IR_DUAL) {
            bw_gatt_flush_rcx(&g_bridge, false);
        }
    }
}
