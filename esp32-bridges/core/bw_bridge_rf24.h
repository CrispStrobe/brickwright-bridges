/*
 * bw_bridge_rf24.h — Portable 2.4 GHz Brick Receiver Codec (Mould King 4.0/6.0
 * BLE-Advertising RF + XN297/BK2425/nRF24L01+ 2.4 GHz GFSK framing).
 *
 * Pure C11, zero heap allocation, freestanding-friendly.
 *
 * Two 2.4 GHz transport paths from an App Store iPad via ESP32 BLE GATT:
 *   1. BLE-Advertising 2.4 GHz hubs (Mould King 4.0 / 6.0):
 *      iPadOS CoreBluetooth blocks custom ManufacturerData advertising, so the
 *      ESP32 receives compact control frames over BLE GATT and broadcasts the
 *      exact 0xFFF0 ManufacturerData RF-in-BLE-Adv packets with ZERO extra
 *      hardware.
 *   2. Proprietary non-BLE 2.4 GHz GFSK receivers (older CaDA 2.4 GHz,
 *      BK2425 / XN297 brick receivers):
 *      ESP32 drives an optional $2 SPI nRF24L01+ module using software XN297
 *      address/payload bit-reversal, CRC-16, and whitening.
 */
#ifndef BW_BRIDGE_RF24_H
#define BW_BRIDGE_RF24_H

#include "bw_bridge_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* BLE GATT envelope magic byte for 2.4 GHz RF commands. */
#define BW_RF24_BLE_MAGIC 0xB5u
#define BW_RF24_MAX_PAYLOAD 40u
#define BW_RF24_MAX_FRAME   (3u + BW_RF24_MAX_PAYLOAD)

/* Standard Mould King BLE Manufacturer Company ID (little-endian: F0 FF). */
#define BW_MK_COMPANY_ID    0xFFF0u
#define BW_MK_ADV_DATA_LEN  24u
#define BW_MK_ADV_STRUCT_LEN (4u + BW_MK_ADV_DATA_LEN) /* [len, 0xFF, 0xF0, 0xFF, 24B] */

/* Maximum XN297 over-the-air packet size (5B addr + up to 25B payload + 2B CRC = 32B). */
#define BW_XN297_ADDR_LEN    5u
#define BW_XN297_MAX_PAYLOAD 25u
#define BW_XN297_MAX_PACKET  (BW_XN297_ADDR_LEN + BW_XN297_MAX_PAYLOAD + 2u)

typedef enum {
    BW_RF24_CMD_MK4_CONNECT     = 0x01,
    BW_RF24_CMD_MK4_CHANNELS    = 0x02, /* 4 x int8 (-7..+7) */
    BW_RF24_CMD_MK6_CONNECT     = 0x03,
    BW_RF24_CMD_MK6_CHANNELS    = 0x04, /* 1B module (0..2) + 6 x int8 (-7..+7) */
    BW_RF24_CMD_RAW_BLE_ADV     = 0x10, /* raw ManufacturerData bytes */
    BW_RF24_CMD_XN297_TX        = 0x20, /* 1B rf_ch + 5B addr + payload (ACK expected) */
    BW_RF24_CMD_XN297_RX        = 0x21, /* 1B rf_ch + 5B addr + payload (air -> BLE) */
    BW_RF24_CMD_XN297_TX_NOACK  = 0x22  /* 1B rf_ch + 5B addr + payload (NOACK) */
} bw_rf24_subcmd_t;

/* Bit-reverse a single byte. */
uint8_t bw_rf24_bitrev8(uint8_t b);

/* CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF). */
uint16_t bw_rf24_crc16(const uint8_t *data, size_t len, uint16_t init);

/*
 * Build a Mould King 4.0 8-byte connect telegram.
 */
void bw_mk4_build_connect(uint8_t out_telegram[8]);

/*
 * Build a Mould King 4.0 8-byte channel control telegram.
 * `speeds[0..3]` are signed speeds in -7..+7 for channels A, B, C, D.
 */
void bw_mk4_build_channels(const int8_t speeds[4], uint8_t out_telegram[8]);

/*
 * Build a Mould King 6.0 10-byte connect telegram.
 */
void bw_mk6_build_connect(uint8_t out_telegram[10]);

/*
 * Build a Mould King 6.0 10-byte channel control telegram.
 * `module` is 0..2; `speeds[0..5]` are signed speeds in -7..+7 for channels A..F.
 */
void bw_mk6_build_channels(uint8_t module, const int8_t speeds[6], uint8_t out_telegram[10]);

/*
 * Wrap a Mould King RF telegram (8 or 10 bytes) into a 24-byte RF-whitened +
 * CRC-16 + BLE-ch37-dewhitened payload suitable for BLE ManufacturerData (0xFFF0).
 */
bw_status_t bw_mk_wrap_rf_payload(const uint8_t *telegram,
                                  size_t telegram_len,
                                  uint8_t out_payload[BW_MK_ADV_DATA_LEN]);

/*
 * Build the complete 28-byte BLE Advertising Manufacturer Specific Data AD
 * structure: [27, 0xFF, 0xF0, 0xFF, <24-byte wrapped RF payload>].
 */
bw_status_t bw_mk_build_ble_adv(const uint8_t *telegram,
                                size_t telegram_len,
                                uint8_t out_adv[BW_MK_ADV_STRUCT_LEN]);

/*
 * Encode a proprietary 2.4 GHz XN297/BK2425 packet for transmission via an
 * nRF24L01+ SPI module (5-byte address + payload -> bit-reversed, CRC-16,
 * XN297-whitened raw buffer of length `5 + payload_len + 2`).
 */
bw_status_t bw_xn297_encode_packet(const uint8_t addr[BW_XN297_ADDR_LEN],
                                   const uint8_t *payload,
                                   size_t payload_len,
                                   uint8_t *out_pkt,
                                   size_t out_cap,
                                   size_t *out_len);

/*
 * Decode & verify an XN297-whitened packet back into 5-byte address + payload.
 */
bw_status_t bw_xn297_decode_packet(const uint8_t *pkt,
                                   size_t pkt_len,
                                   uint8_t out_addr[BW_XN297_ADDR_LEN],
                                   uint8_t *out_payload,
                                   size_t out_cap,
                                   size_t *out_payload_len);

/*
 * Streaming BLE RX parser for 2.4 GHz RF envelopes:
 *   [0xB5, sub_cmd, payload_len, payload[0..payload_len-1]]
 */
typedef struct {
    uint8_t  buf[BW_RF24_MAX_FRAME];
    size_t   pos;
    size_t   expected_total;
    uint32_t frames_ok;
    uint32_t frames_err;
} bw_rf24_parser_t;

void bw_rf24_parser_init(bw_rf24_parser_t *p);

bw_status_t bw_rf24_encode_ble_frame(bw_rf24_subcmd_t subcmd,
                                     const uint8_t *payload,
                                     size_t payload_len,
                                     uint8_t *out_buf,
                                     size_t out_cap,
                                     size_t *out_len);

int bw_rf24_parser_feed(bw_rf24_parser_t *p,
                        const uint8_t *data,
                        size_t len,
                        bw_frame_cb_t cb,
                        void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* BW_BRIDGE_RF24_H */
