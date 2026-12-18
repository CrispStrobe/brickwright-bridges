/*
 * bw_bridge_gatt.h — Unified BLE GATT Bridge state machine for EV3, NXT, RCX.
 *
 * Bridges a single BLE GATT peripheral (Nordic UART Service + Control char)
 * to a downstream LEGO hub transport (Classic-BT SPP for EV3/NXT, or
 * 38 kHz IR UART/RMT for RCX).
 *
 * Zero heap allocation, freestanding C11.
 */
#ifndef BW_BRIDGE_GATT_H
#define BW_BRIDGE_GATT_H

#include "bw_bridge_ev3.h"
#include "bw_bridge_nxt.h"
#include "bw_bridge_pf.h"
#include "bw_bridge_rcx.h"
#include "bw_bridge_rf24.h"
#include "bw_bridge_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BW_STATUS_PACKET_LEN 12u
#define BW_TARGET_NAME_MAX   32u

typedef void (*bw_ctrl_action_cb_t)(bw_ctrl_opcode_t op,
                                    const uint8_t *arg,
                                    size_t arg_len,
                                    void *ctx);

typedef struct {
    bw_bridge_mode_t mode;
    bw_link_state_t  link_state;
    int8_t           rssi;
    uint16_t         att_mtu; /* Negotiated ATT MTU (23..517) */
    uint8_t          options; /* BW_OPT_* bitmask */

    char             target[BW_TARGET_NAME_MAX];
    uint16_t         tx_frames; /* Client -> Hub complete frames */
    uint16_t         rx_frames; /* Hub -> Client complete frames */
    uint16_t         err_count;

    /* Framing parsers for both directions */
    union {
        struct {
            bw_ev3_parser_t ble_rx;
            bw_ev3_parser_t hub_rx;
        } ev3;
        struct {
            bw_nxt_parser_t ble_rx;
            bw_nxt_parser_t hub_rx;
        } nxt;
        struct {
            bw_rcx_parser_t      ble_rx;
            bw_rcx_parser_t      hub_rx;
            bw_rcx_echo_filter_t echo;
            bw_pf_parser_t       pf_rx;
            uint8_t              ir_active; /* 0 = none, 1 = RCX, 2 = PF */
        } rcx;
        struct {
            bw_pf_parser_t       ble_rx;
        } pf;
        struct {
            bw_rf24_parser_t     ble_rx;
            bw_rf24_parser_t     hub_rx;
        } rf24;
    } proto;

    bw_ble_notify_cb_t  ble_tx_notify;
    bw_ble_notify_cb_t  ble_ctrl_notify;
    bw_hub_write_cb_t   hub_write;
    bw_ctrl_action_cb_t ctrl_action;
    void               *cb_ctx;
} bw_gatt_bridge_t;

void bw_gatt_bridge_init(bw_gatt_bridge_t *b,
                         bw_bridge_mode_t mode,
                         bw_ble_notify_cb_t ble_tx_notify,
                         bw_ble_notify_cb_t ble_ctrl_notify,
                         bw_hub_write_cb_t hub_write,
                         bw_ctrl_action_cb_t ctrl_action,
                         void *cb_ctx);

void bw_gatt_bridge_reset_parsers(bw_gatt_bridge_t *b);
void bw_gatt_bridge_set_mtu(bw_gatt_bridge_t *b, uint16_t att_mtu);
void bw_gatt_bridge_set_link_state(bw_gatt_bridge_t *b, bw_link_state_t state, int8_t rssi);

/* Max notification payload bytes per BLE ATT packet = att_mtu - 3. */
size_t bw_gatt_max_chunk(const bw_gatt_bridge_t *b);

/*
 * Encode the 12-byte Control/Status TLV payload into `out[0..out_cap)`.
 */
bw_status_t bw_gatt_encode_status(const bw_gatt_bridge_t *b,
                                  uint8_t *out,
                                  size_t out_cap,
                                  size_t *out_len);

/*
 * Send arbitrary bytes over BLE TX Notify in ATT-MTU-sized chunks.
 * Returns true if every chunk callback succeeded.
 */
bool bw_gatt_send_ble_chunked(bw_gatt_bridge_t *b, const uint8_t *data, size_t len);

/*
 * Handle incoming bytes written by the BLE client to the RX characteristic.
 * Reassembles & validates frames, then forwards each complete frame to `hub_write`.
 */
int bw_gatt_on_ble_rx(bw_gatt_bridge_t *b, const uint8_t *data, size_t len);

/*
 * Handle incoming bytes from the downstream hub (SPP / UART / IR).
 * Applies RCX echo suppression (if in RCX mode), reassembles & validates frames,
 * and notifies each complete frame back over BLE TX in MTU-sized chunks.
 */
int bw_gatt_on_hub_rx(bw_gatt_bridge_t *b, const uint8_t *data, size_t len);

/*
 * Flush pending RCX frame after an inter-frame idle gap (~15 ms at 2400 baud).
 * `from_hub == true` flushes hub->BLE parser; `false` flushes BLE->hub parser.
 */
int bw_gatt_flush_rcx(bw_gatt_bridge_t *b, bool from_hub);

/*
 * Handle a write to the Control/Status characteristic.
 */
bw_status_t bw_gatt_on_ctrl_write(bw_gatt_bridge_t *b, const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* BW_BRIDGE_GATT_H */
