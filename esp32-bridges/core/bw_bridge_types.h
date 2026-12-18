/*
 * bw_bridge_types.h — Shared constants, GATT UUIDs, and types for
 * Brickwright ESP32 BLE hardware bridges (EV3, NXT, RCX).
 *
 * Pure C11, zero heap allocation, freestanding-friendly.
 * Compiles with GCC, Clang, Arduino-ESP32, ESP-IDF, and CrispLLVM
 * (Xtensa LX6 / RISC-V RV32).
 */
#ifndef BW_BRIDGE_TYPES_H
#define BW_BRIDGE_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Freestanding memory primitives so the C11 core compiles cleanly with
 * `-ffreestanding` on bare-metal ARM (RP2040 / nRF52833), RISC-V (ESP32-C3),
 * and AVR (ATmega328P / ATmega2560) even when `<string.h>` / libc is absent.
 */
static inline void bw_memset(void *dst, uint8_t val, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; ++i) {
        p[i] = val;
    }
}

static inline void bw_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; ++i) {
        d[i] = s[i];
    }
}

#ifdef __cplusplus
extern "C" {
#endif

/* Protocol version reported in the Control/Status characteristic. */
#define BW_BRIDGE_PROTO_VERSION 1u

/*
 * Unified Brickwright BLE GATT Profile (Nordic UART Service + Control char).
 * Every characteristic UUID is unique within the service so Brickwright's
 * scratchlink/ble.rs `require_unique_notification()` check always succeeds.
 */
#define BW_GATT_SERVICE_UUID "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define BW_GATT_CHAR_RX_UUID "6e400002-b5a3-f393-e0a9-e50e24dcca9e" /* Write / WriteNR: Client -> Hub */
#define BW_GATT_CHAR_TX_UUID "6e400003-b5a3-f393-e0a9-e50e24dcca9e" /* Notify:          Hub -> Client */
#define BW_GATT_CHAR_CTRL_UUID "6e400004-b5a3-f393-e0a9-e50e24dcca9e" /* Read/Write/Notify: Control/Status */

/* Minimum BLE ATT MTU (23 bytes -> 20-byte attribute payload). */
#define BW_BLE_MIN_ATT_MTU 23u
#define BW_BLE_MAX_ATT_MTU 517u
#define BW_BLE_ATT_OVERHEAD 3u

typedef enum {
    BW_MODE_UNKNOWN = 0,
    BW_MODE_EV3 = 1,
    BW_MODE_NXT = 2,
    BW_MODE_RCX = 3,
    BW_MODE_PF = 4,            /* LEGO Power Functions / CaDA / Mould King PF 38 kHz IR */
    BW_MODE_IR_DUAL = 5,       /* Unified 38 kHz IR: auto-multiplexes RCX + PF on one ESP32 */
    BW_MODE_RF24_BLE_ADV = 6,  /* Mould King 4.0/6.0 BLE-Advertising 2.4 GHz (zero extra HW) */
    BW_MODE_RF24_NRF24 = 7     /* Proprietary 2.4 GHz GFSK (CaDA/XN297/BK2425 via SPI nRF24L01+) */
} bw_bridge_mode_t;

typedef enum {
    BW_LINK_IDLE = 0,
    BW_LINK_SCANNING = 1,
    BW_LINK_CONNECTING = 2,
    BW_LINK_CONNECTED = 3,
    BW_LINK_ERROR = 4
} bw_link_state_t;

typedef enum {
    BW_CTRL_GET_STATUS = 0x01,
    BW_CTRL_SET_TARGET = 0x02,
    BW_CTRL_RECONNECT = 0x03,
    BW_CTRL_RESET = 0x04,
    BW_CTRL_SET_OPTIONS = 0x05
} bw_ctrl_opcode_t;

/* Option flags for BW_CTRL_SET_OPTIONS (RCX / general). */
#define BW_OPT_RCX_ECHO_SUPPRESS (1u << 0)
#define BW_OPT_RCX_BAUD_4800     (1u << 1)
#define BW_OPT_NXT_KEEPALIVE     (1u << 2)

typedef enum {
    BW_OK = 0,
    BW_ERR_INVALID_ARG = -1,
    BW_ERR_OVERFLOW = -2,
    BW_ERR_BAD_FRAME = -3,
    BW_ERR_CHECKSUM = -4,
    BW_ERR_COMPLEMENT = -5,
    BW_ERR_INCOMPLETE = -6
} bw_status_t;

/* Callback invoked when a complete framed packet is parsed. */
typedef void (*bw_frame_cb_t)(const uint8_t *frame, size_t len, void *ctx);

/* Callback invoked when a BLE GATT notification chunk is ready to transmit. */
typedef bool (*bw_ble_notify_cb_t)(const uint8_t *chunk, size_t len, void *ctx);

/* Callback invoked to send raw bytes to the downstream hub (SPP / UART / IR). */
typedef bool (*bw_hub_write_cb_t)(const uint8_t *data, size_t len, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* BW_BRIDGE_TYPES_H */
