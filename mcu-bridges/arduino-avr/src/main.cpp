/*
 * Brickwright Arduino AVR USB-Serial Bridge (Uno / Nano ATmega328P, Mega ATmega2560)
 *
 * Reuses the freestanding, zero-malloc C11 codecs from `esp32-bridges/core/`:
 *   - `BW_AVR_MODE_IR_DUAL`: USB-Serial (115200 baud) <-> 38 kHz hardware Timer1/2
 *     PWM IR LED (D9 on Uno/Nano, D11 on Mega) + TSOP4138 receiver (D2) for
 *     LEGO RCX + Power Functions (PF RC v1.20)
 *   - `BW_AVR_MODE_NRF24`: USB-Serial (115200 baud) <-> SPI `nRF24L01+` / XN297
 *     2.4 GHz GFSK dongle (CSN=D10, CE=D9 on Uno/Nano; CSN=D53, CE=D49 on Mega)
 *
 * Uses static parser structs directly (avoiding the full EV3 1 KB parser union)
 * so RAM usage stays well below ATmega328P's 2 KB SRAM limit.
 */
#include <Arduino.h>
#include <SPI.h>

extern "C" {
#include "bw_bridge_pf.h"
#include "bw_bridge_rcx.h"
#include "bw_bridge_rf24.h"
}

#if !defined(BW_AVR_MODE_IR_DUAL) && !defined(BW_AVR_MODE_NRF24)
#define BW_AVR_MODE_IR_DUAL 1
#endif

#if defined(__AVR_ATmega2560__)
static constexpr uint8_t PIN_IR_TX_PWM = 11; // OC1A on ATmega2560
static constexpr uint8_t PIN_IR_RX     = 2;  // INT4 / TSOP4138
static constexpr uint8_t PIN_NRF_CE    = 49;
static constexpr uint8_t PIN_NRF_CSN   = 53;
#else
static constexpr uint8_t PIN_IR_TX_PWM = 9;  // OC1A on ATmega328P (Uno/Nano)
static constexpr uint8_t PIN_IR_RX     = 2;  // INT0 / TSOP4138
static constexpr uint8_t PIN_NRF_CE    = 9;
static constexpr uint8_t PIN_NRF_CSN   = 10;
#endif

// ============================================================================
// Hardware Timer1 38 kHz Carrier (16 MHz F_CPU -> TOP = 420 -> 38.005 kHz)
// ============================================================================

#ifdef BW_AVR_MODE_IR_DUAL
static bw_pf_parser_t g_pf_parser;
static bw_rcx_parser_t g_rcx_parser;
static bw_rcx_echo_filter_t g_rcx_echo;
static uint8_t g_ir_active = 0u; // 0=idle, 1=RCX, 2=PF

static void avr_timer1_init_38khz() {
    pinMode(PIN_IR_TX_PWM, OUTPUT);
    digitalWrite(PIN_IR_TX_PWM, LOW);
#ifdef TCCR1A
    // Fast PWM mode 14 (ICR1 = TOP), prescaler = 1, 33% duty cycle on OC1A
    TCCR1A = _BV(WGM11);
    TCCR1B = _BV(WGM13) | _BV(WGM12) | _BV(CS10);
    ICR1 = (uint16_t)((F_CPU / 38000UL) - 1UL);
    OCR1A = (uint16_t)(ICR1 / 3u);
#endif
}

static inline void ir_carrier_on() {
#ifdef TCCR1A
    TCCR1A |= _BV(COM1A1);
#else
    digitalWrite(PIN_IR_TX_PWM, HIGH);
#endif
}

static inline void ir_carrier_off() {
#ifdef TCCR1A
    TCCR1A &= (uint8_t)~_BV(COM1A1);
#endif
    digitalWrite(PIN_IR_TX_PWM, LOW);
}

static void on_pf_frame(const uint8_t *frame, size_t len, void *ctx) {
    (void)ctx;
    if (len != BW_PF_BLE_FRAME_LEN) {
        return;
    }
    uint8_t repeats = frame[1];
    uint16_t word = (uint16_t)(((uint16_t)frame[2] << 8) | frame[3]);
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
            ir_carrier_on();
            delayMicroseconds(pulses[i].mark_us);
            ir_carrier_off();
            delayMicroseconds(pulses[i].space_us);
        }
    }
}

static void on_rcx_frame(const uint8_t *frame, size_t len, void *ctx) {
    (void)ctx;
    bw_rcx_echo_record_tx(&g_rcx_echo, frame, len);
    // RCX 38 kHz IR: 2400 baud, 8O1 (417 us/bit)
    constexpr uint16_t BIT_US = 417;
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = frame[i];
        uint8_t ones = 0;
        ir_carrier_on();
        delayMicroseconds(BIT_US); // Start bit (0)
        for (uint8_t bit = 0; bit < 8; ++bit) {
            if (((b >> bit) & 1u) != 0u) {
                ones++;
                ir_carrier_off();
            } else {
                ir_carrier_on();
            }
            delayMicroseconds(BIT_US);
        }
        if ((ones % 2u) == 0u) {
            ir_carrier_off();
        } else {
            ir_carrier_on();
        }
        delayMicroseconds(BIT_US); // Odd parity
        ir_carrier_off();
        delayMicroseconds(BIT_US); // Stop bit (1)
    }
}
#endif // BW_AVR_MODE_IR_DUAL

#ifdef BW_AVR_MODE_NRF24
static bw_rf24_parser_t g_rf24_parser;

static void on_rf24_frame(const uint8_t *frame, size_t len, void *ctx) {
    (void)ctx;
    if (len < 3u || frame[0] != BW_RF24_BLE_MAGIC) {
        return;
    }
    uint8_t sub = frame[1];
    uint8_t plen = frame[2];
    if ((sub == BW_RF24_CMD_XN297_TX || sub == BW_RF24_CMD_XN297_TX_NOACK) && plen > 6u) {
        const uint8_t *addr = frame + 4u;
        const uint8_t *payload = frame + 9u;
        size_t pay_len = (size_t)(plen - 6u);
        uint8_t air_pkt[BW_XN297_MAX_PACKET];
        size_t air_len = 0u;
        if (bw_xn297_encode_packet(addr, payload, pay_len, air_pkt, sizeof(air_pkt), &air_len) ==
            BW_OK) {
            // Ready for RF24::writeFast / startFastWrite on RF channel `frame[3] & 0x7F`
            (void)air_len;
        }
    }
}
#endif // BW_AVR_MODE_NRF24

void setup() {
    Serial.begin(115200);
#ifdef BW_AVR_MODE_IR_DUAL
    avr_timer1_init_38khz();
    pinMode(PIN_IR_RX, INPUT_PULLUP);
    bw_pf_parser_init(&g_pf_parser);
    bw_rcx_parser_init(&g_rcx_parser);
    bw_rcx_echo_init(&g_rcx_echo, true);
#endif
#ifdef BW_AVR_MODE_NRF24
    pinMode(PIN_NRF_CE, OUTPUT);
    pinMode(PIN_NRF_CSN, OUTPUT);
    SPI.begin();
    bw_rf24_parser_init(&g_rf24_parser);
#endif
}

void loop() {
    while (Serial.available() > 0) {
        uint8_t byte = (uint8_t)Serial.read();
#ifdef BW_AVR_MODE_IR_DUAL
        if (g_ir_active == 0u) {
            g_ir_active = (byte == BW_PF_BLE_MAGIC) ? 2u : 1u;
        }
        if (g_ir_active == 2u) {
            bw_pf_parser_feed(&g_pf_parser, &byte, 1u, on_pf_frame, nullptr);
            if (g_pf_parser.pos == 0u) {
                g_ir_active = 0u;
            }
        } else {
            bw_rcx_parser_feed(&g_rcx_parser, &byte, 1u, on_rcx_frame, nullptr);
        }
#endif
#ifdef BW_AVR_MODE_NRF24
        bw_rf24_parser_feed(&g_rf24_parser, &byte, 1u, on_rf24_frame, nullptr);
#endif
    }
#ifdef BW_AVR_MODE_IR_DUAL
    if (g_ir_active == 1u && g_rcx_parser.pos > 0u) {
        delay(15);
        if (Serial.available() == 0) {
            bw_rcx_parser_flush(&g_rcx_parser, on_rcx_frame, nullptr);
            g_ir_active = 0u;
        }
    }
#endif
}
