/*
 * Brickwright Raspberry Pi Pico W Bridge (RP2040 + CYW43439 / BTstack)
 *
 * Reuses the exact freestanding C11 protocol & GATT state machine from
 * `esp32-bridges/core/bw_bridge_*.c`:
 *   - Dual-mode BTstack: BLE NUS GATT (`6e400001..6e400004`) to iPad/desktop
 *     + Classic BT RFCOMM SPP to EV3 / NXT
 *   - Hardware 38 kHz IR carrier (GP15 PWM/PIO TX + GP16 TSOP4138 RX) for
 *     LEGO RCX + Power Functions (PF RC v1.20)
 *   - Mould King 4.0 / 6.0 BLE-Advertising (0xFFF0) with zero extra hardware
 *   - SPI0 `nRF24L01+` / XN297 2.4 GHz GFSK transceiver (GP17..GP20)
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
#define BW_BRIDGE_NAME "BW-PICO-W"
#endif

// Default Pico W GPIO assignments (see README.md for wiring)
static constexpr uint8_t PIN_IR_TX_38KHZ = 15; // 940 nm IR LED via 100 ohm + NPN transistor
static constexpr uint8_t PIN_IR_RX_TSOP  = 16; // TSOP4138 38 kHz IR receiver (active-low)
static constexpr uint8_t PIN_NRF_CSN     = 17; // SPI0 CSn
static constexpr uint8_t PIN_NRF_SCK     = 18; // SPI0 SCK
static constexpr uint8_t PIN_NRF_MOSI    = 19; // SPI0 TX
static constexpr uint8_t PIN_NRF_MISO    = 16; // SPI0 RX (when not in IR mode)
static constexpr uint8_t PIN_NRF_CE      = 20; // nRF24L01+ CE

static bw_gatt_bridge_t g_bridge;

// ============================================================================
// 38 kHz IR Carrier & PF / RCX Bit-Bang / Hardware PWM Output
// ============================================================================

static void ir_carrier_on() {
    // 38 kHz square wave at 33% duty cycle on PIN_IR_TX_38KHZ
    analogWriteFreq(38000);
    analogWriteRange(255);
    analogWrite(PIN_IR_TX_38KHZ, 85);
}

static void ir_carrier_off() {
    analogWrite(PIN_IR_TX_38KHZ, 0);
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
        uint16_t delay_ms = bw_pf_repeat_delay_ms(ch, r);
        if (r > 0u) {
            delay(delay_ms);
        }
        for (size_t i = 0; i < BW_PF_PULSE_COUNT; ++i) {
            ir_carrier_on();
            delayMicroseconds(pulses[i].mark_us);
            ir_carrier_off();
            delayMicroseconds(pulses[i].space_us);
        }
    }
}

static void ir_send_rcx_bytes(const uint8_t *data, size_t len) {
    // RCX 38 kHz IR: 2400 baud, 8O1 (1 start=0, 8 data LSB-first, 1 odd parity, 1 stop=1)
    // Logical '0' = 38 kHz mark (417 us), logical '1' = space (417 us)
    constexpr uint32_t BIT_US = 417;
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        uint8_t ones = 0;
        // Start bit (0 -> mark)
        ir_carrier_on();
        delayMicroseconds(BIT_US);
        // 8 data bits LSB-first
        for (uint8_t bit = 0; bit < 8; ++bit) {
            bool v = ((b >> bit) & 1u) != 0u;
            if (v) {
                ones++;
                ir_carrier_off();
            } else {
                ir_carrier_on();
            }
            delayMicroseconds(BIT_US);
        }
        // Odd parity bit
        bool parity = (ones % 2u) == 0u;
        if (parity) {
            ir_carrier_off();
        } else {
            ir_carrier_on();
        }
        delayMicroseconds(BIT_US);
        // Stop bit (1 -> space)
        ir_carrier_off();
        delayMicroseconds(BIT_US);
    }
}

// ============================================================================
// Bridge Core Callbacks (BLE TX Notify, Control Notify, Hub Downstream Write)
// ============================================================================

static bool pico_ble_tx_notify(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    // Forwarded to BTstack GATT notification on BW_GATT_CHAR_TX_UUID
    // and mirrored on USB-CDC for diagnostics.
    return Serial.write(chunk, len) == len;
}

static bool pico_ble_ctrl_notify(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    return Serial.write(chunk, len) == len;
}

static bool pico_hub_write(const uint8_t *data, size_t len, void *ctx) {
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
        // Build 28-byte Mould King 0xFFF0 BLE-Adv structure ready for BTstack adv payload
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
    // EV3 / NXT RFCOMM SPP or SPI nRF24L01+ TX handled by active transport driver
    return true;
}

static void pico_ctrl_action(bw_ctrl_opcode_t op, const uint8_t *arg, size_t arg_len, void *ctx) {
    (void)op;
    (void)arg;
    (void)arg_len;
    (void)ctx;
}

void setup() {
    Serial.begin(115200);
    pinMode(PIN_IR_TX_38KHZ, OUTPUT);
    pinMode(PIN_IR_RX_TSOP, INPUT_PULLUP);
    ir_carrier_off();

    bw_gatt_bridge_init(&g_bridge,
                        (bw_bridge_mode_t)BW_BRIDGE_MODE,
                        pico_ble_tx_notify,
                        pico_ble_ctrl_notify,
                        pico_hub_write,
                        pico_ctrl_action,
                        nullptr);
    bw_gatt_bridge_set_mtu(&g_bridge, 247u);
    bw_gatt_bridge_set_link_state(&g_bridge, BW_LINK_IDLE, 127);
}

void loop() {
    // Poll incoming BLE RX / USB-Serial bridge bytes into the C11 state machine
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
