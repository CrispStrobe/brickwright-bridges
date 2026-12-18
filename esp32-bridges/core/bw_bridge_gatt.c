/*
 * bw_bridge_gatt.c — Unified BLE GATT Bridge state machine for EV3, NXT, RCX.
 */
#include "bw_bridge_gatt.h"

#include <string.h>

static void on_client_frame_ready(const uint8_t *frame, size_t len, void *ctx) {
    bw_gatt_bridge_t *b = (bw_gatt_bridge_t *)ctx;
    if (!b) {
        return;
    }
    if (b->mode == BW_MODE_RCX ||
        (b->mode == BW_MODE_IR_DUAL && len >= 3u && frame[0] == BW_RCX_HEADER_0)) {
        bw_rcx_echo_record_tx(&b->proto.rcx.echo, frame, len);
    }
    if (b->hub_write && b->hub_write(frame, len, b->cb_ctx)) {
        b->tx_frames++;
    } else {
        b->err_count++;
    }
}

static void on_hub_frame_ready(const uint8_t *frame, size_t len, void *ctx) {
    bw_gatt_bridge_t *b = (bw_gatt_bridge_t *)ctx;
    if (!b) {
        return;
    }
    if (bw_gatt_send_ble_chunked(b, frame, len)) {
        b->rx_frames++;
    } else {
        b->err_count++;
    }
}

void bw_gatt_bridge_reset_parsers(bw_gatt_bridge_t *b) {
    if (!b) {
        return;
    }
    switch (b->mode) {
        case BW_MODE_EV3:
            bw_ev3_parser_init(&b->proto.ev3.ble_rx);
            bw_ev3_parser_init(&b->proto.ev3.hub_rx);
            break;
        case BW_MODE_NXT:
            bw_nxt_parser_init(&b->proto.nxt.ble_rx);
            bw_nxt_parser_init(&b->proto.nxt.hub_rx);
            break;
        case BW_MODE_RCX:
        case BW_MODE_IR_DUAL:
            bw_rcx_parser_init(&b->proto.rcx.ble_rx);
            bw_rcx_parser_init(&b->proto.rcx.hub_rx);
            bw_rcx_echo_init(&b->proto.rcx.echo, (b->options & BW_OPT_RCX_ECHO_SUPPRESS) != 0u);
            bw_pf_parser_init(&b->proto.rcx.pf_rx);
            b->proto.rcx.ir_active = 0u;
            break;
        case BW_MODE_PF:
            bw_pf_parser_init(&b->proto.pf.ble_rx);
            break;
        case BW_MODE_RF24_BLE_ADV:
        case BW_MODE_RF24_NRF24:
            bw_rf24_parser_init(&b->proto.rf24.ble_rx);
            bw_rf24_parser_init(&b->proto.rf24.hub_rx);
            break;
        default:
            break;
    }
}

void bw_gatt_bridge_init(bw_gatt_bridge_t *b,
                         bw_bridge_mode_t mode,
                         bw_ble_notify_cb_t ble_tx_notify,
                         bw_ble_notify_cb_t ble_ctrl_notify,
                         bw_hub_write_cb_t hub_write,
                         bw_ctrl_action_cb_t ctrl_action,
                         void *cb_ctx) {
    if (!b) {
        return;
    }
    memset(b, 0, sizeof(*b));
    b->mode = mode;
    b->link_state = BW_LINK_IDLE;
    b->rssi = 127; /* Scratch Link convention for unknown RSSI */
    b->att_mtu = BW_BLE_MIN_ATT_MTU;
    if (mode == BW_MODE_RCX || mode == BW_MODE_IR_DUAL) {
        b->options = BW_OPT_RCX_ECHO_SUPPRESS;
    } else if (mode == BW_MODE_NXT) {
        b->options = BW_OPT_NXT_KEEPALIVE;
    }
    b->ble_tx_notify = ble_tx_notify;
    b->ble_ctrl_notify = ble_ctrl_notify;
    b->hub_write = hub_write;
    b->ctrl_action = ctrl_action;
    b->cb_ctx = cb_ctx;
    bw_gatt_bridge_reset_parsers(b);
}

void bw_gatt_bridge_set_mtu(bw_gatt_bridge_t *b, uint16_t att_mtu) {
    if (!b) {
        return;
    }
    if (att_mtu < BW_BLE_MIN_ATT_MTU) {
        att_mtu = BW_BLE_MIN_ATT_MTU;
    } else if (att_mtu > BW_BLE_MAX_ATT_MTU) {
        att_mtu = BW_BLE_MAX_ATT_MTU;
    }
    b->att_mtu = att_mtu;
}

void bw_gatt_bridge_set_link_state(bw_gatt_bridge_t *b, bw_link_state_t state, int8_t rssi) {
    if (!b) {
        return;
    }
    b->link_state = state;
    b->rssi = rssi;
    if (b->ble_ctrl_notify) {
        uint8_t status[BW_STATUS_PACKET_LEN];
        size_t slen = 0u;
        if (bw_gatt_encode_status(b, status, sizeof(status), &slen) == BW_OK) {
            (void)b->ble_ctrl_notify(status, slen, b->cb_ctx);
        }
    }
}

size_t bw_gatt_max_chunk(const bw_gatt_bridge_t *b) {
    if (!b || b->att_mtu <= BW_BLE_ATT_OVERHEAD) {
        return BW_BLE_MIN_ATT_MTU - BW_BLE_ATT_OVERHEAD;
    }
    return (size_t)(b->att_mtu - BW_BLE_ATT_OVERHEAD);
}

bw_status_t bw_gatt_encode_status(const bw_gatt_bridge_t *b,
                                  uint8_t *out,
                                  size_t out_cap,
                                  size_t *out_len) {
    if (!b || !out || !out_len) {
        return BW_ERR_INVALID_ARG;
    }
    if (out_cap < BW_STATUS_PACKET_LEN) {
        return BW_ERR_OVERFLOW;
    }
    out[0] = (uint8_t)BW_BRIDGE_PROTO_VERSION;
    out[1] = (uint8_t)b->mode;
    out[2] = (uint8_t)b->link_state;
    out[3] = (uint8_t)b->rssi;
    out[4] = (uint8_t)(b->att_mtu & 0xFFu);
    out[5] = (uint8_t)((b->att_mtu >> 8) & 0xFFu);
    out[6] = (uint8_t)(b->tx_frames & 0xFFu);
    out[7] = (uint8_t)((b->tx_frames >> 8) & 0xFFu);
    out[8] = (uint8_t)(b->rx_frames & 0xFFu);
    out[9] = (uint8_t)((b->rx_frames >> 8) & 0xFFu);
    out[10] = (uint8_t)(b->err_count & 0xFFu);
    out[11] = (uint8_t)((b->err_count >> 8) & 0xFFu);
    *out_len = BW_STATUS_PACKET_LEN;
    return BW_OK;
}

bool bw_gatt_send_ble_chunked(bw_gatt_bridge_t *b, const uint8_t *data, size_t len) {
    if (!b || !b->ble_tx_notify || (!data && len > 0u)) {
        return false;
    }
    size_t max_chunk = bw_gatt_max_chunk(b);
    size_t offset = 0u;
    while (offset < len) {
        size_t chunk = len - offset;
        if (chunk > max_chunk) {
            chunk = max_chunk;
        }
        if (!b->ble_tx_notify(data + offset, chunk, b->cb_ctx)) {
            return false;
        }
        offset += chunk;
    }
    return true;
}

int bw_gatt_on_ble_rx(bw_gatt_bridge_t *b, const uint8_t *data, size_t len) {
    if (!b || (!data && len > 0u)) {
        return BW_ERR_INVALID_ARG;
    }
    switch (b->mode) {
        case BW_MODE_EV3: {
            uint32_t prev_err = b->proto.ev3.ble_rx.frames_err;
            int n = bw_ev3_parser_feed(&b->proto.ev3.ble_rx, data, len, on_client_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.ev3.ble_rx.frames_err - prev_err));
            return n;
        }
        case BW_MODE_NXT: {
            uint32_t prev_err = b->proto.nxt.ble_rx.frames_err;
            int n = bw_nxt_parser_feed(&b->proto.nxt.ble_rx, data, len, on_client_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.nxt.ble_rx.frames_err - prev_err));
            return n;
        }
        case BW_MODE_RCX: {
            uint32_t prev_err = b->proto.rcx.ble_rx.frames_err;
            int n = bw_rcx_parser_feed(&b->proto.rcx.ble_rx, data, len, on_client_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.rcx.ble_rx.frames_err - prev_err));
            return n;
        }
        case BW_MODE_PF: {
            uint32_t prev_err = b->proto.pf.ble_rx.frames_err;
            int n = bw_pf_parser_feed(&b->proto.pf.ble_rx, data, len, on_client_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.pf.ble_rx.frames_err - prev_err));
            return n;
        }
        case BW_MODE_IR_DUAL: {
            /*
             * Auto-multiplex RCX (0x55 0xFF 0x00 ...) and PF (0xA5 rep hi lo)
             * on the same 38 kHz IR ESP32 hardware.
             */
            int total = 0;
            for (size_t i = 0; i < len; ++i) {
                uint8_t byte = data[i];
                if (b->proto.rcx.ir_active == 0u) {
                    if (byte == BW_PF_BLE_MAGIC) {
                        b->proto.rcx.ir_active = 2u;
                    } else if (byte == BW_RCX_HEADER_0) {
                        b->proto.rcx.ir_active = 1u;
                    } else {
                        b->err_count++;
                        continue;
                    }
                }
                if (b->proto.rcx.ir_active == 2u) {
                    uint32_t pe = b->proto.rcx.pf_rx.frames_err;
                    int n = bw_pf_parser_feed(&b->proto.rcx.pf_rx, &byte, 1u, on_client_frame_ready, b);
                    b->err_count = (uint16_t)(b->err_count + (b->proto.rcx.pf_rx.frames_err - pe));
                    if (n > 0) {
                        total += n;
                    }
                    if (b->proto.rcx.pf_rx.pos == 0u) {
                        b->proto.rcx.ir_active = 0u;
                    }
                } else {
                    uint32_t pe = b->proto.rcx.ble_rx.frames_err;
                    int n = bw_rcx_parser_feed(&b->proto.rcx.ble_rx, &byte, 1u, on_client_frame_ready, b);
                    b->err_count = (uint16_t)(b->err_count + (b->proto.rcx.ble_rx.frames_err - pe));
                    if (n > 0) {
                        total += n;
                    }
                }
            }
            return total;
        }
        case BW_MODE_RF24_BLE_ADV:
        case BW_MODE_RF24_NRF24: {
            uint32_t prev_err = b->proto.rf24.ble_rx.frames_err;
            int n = bw_rf24_parser_feed(&b->proto.rf24.ble_rx, data, len, on_client_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.rf24.ble_rx.frames_err - prev_err));
            return n;
        }
        default:
            return BW_ERR_INVALID_ARG;
    }
}

int bw_gatt_on_hub_rx(bw_gatt_bridge_t *b, const uint8_t *data, size_t len) {
    if (!b || (!data && len > 0u)) {
        return BW_ERR_INVALID_ARG;
    }
    switch (b->mode) {
        case BW_MODE_EV3: {
            uint32_t prev_err = b->proto.ev3.hub_rx.frames_err;
            int n = bw_ev3_parser_feed(&b->proto.ev3.hub_rx, data, len, on_hub_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.ev3.hub_rx.frames_err - prev_err));
            return n;
        }
        case BW_MODE_NXT: {
            uint32_t prev_err = b->proto.nxt.hub_rx.frames_err;
            int n = bw_nxt_parser_feed(&b->proto.nxt.hub_rx, data, len, on_hub_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.nxt.hub_rx.frames_err - prev_err));
            return n;
        }
        case BW_MODE_RCX:
        case BW_MODE_IR_DUAL: {
            uint8_t filtered[128];
            int total_emitted = 0;
            size_t offset = 0u;
            while (offset < len) {
                size_t step = len - offset;
                if (step > sizeof(filtered)) {
                    step = sizeof(filtered);
                }
                size_t kept = bw_rcx_echo_filter_rx(
                    &b->proto.rcx.echo, data + offset, step, filtered, sizeof(filtered));
                if (kept > 0u) {
                    uint32_t prev_err = b->proto.rcx.hub_rx.frames_err;
                    int n = bw_rcx_parser_feed(
                        &b->proto.rcx.hub_rx, filtered, kept, on_hub_frame_ready, b);
                    b->err_count =
                        (uint16_t)(b->err_count + (b->proto.rcx.hub_rx.frames_err - prev_err));
                    if (n > 0) {
                        total_emitted += n;
                    }
                }
                offset += step;
            }
            return total_emitted;
        }
        case BW_MODE_RF24_BLE_ADV:
        case BW_MODE_RF24_NRF24: {
            uint32_t prev_err = b->proto.rf24.hub_rx.frames_err;
            int n = bw_rf24_parser_feed(&b->proto.rf24.hub_rx, data, len, on_hub_frame_ready, b);
            b->err_count = (uint16_t)(b->err_count + (b->proto.rf24.hub_rx.frames_err - prev_err));
            return n;
        }
        default:
            return BW_ERR_INVALID_ARG;
    }
}

int bw_gatt_flush_rcx(bw_gatt_bridge_t *b, bool from_hub) {
    if (!b || (b->mode != BW_MODE_RCX && b->mode != BW_MODE_IR_DUAL)) {
        return BW_ERR_INVALID_ARG;
    }
    bw_rcx_parser_t *p = from_hub ? &b->proto.rcx.hub_rx : &b->proto.rcx.ble_rx;
    bw_frame_cb_t cb = from_hub ? on_hub_frame_ready : on_client_frame_ready;
    uint32_t prev_err = p->frames_err;
    int res = bw_rcx_parser_flush(p, cb, b);
    b->err_count = (uint16_t)(b->err_count + (p->frames_err - prev_err));
    if (!from_hub && b->mode == BW_MODE_IR_DUAL && b->proto.rcx.ir_active == 1u) {
        b->proto.rcx.ir_active = 0u;
    }
    return res;
}

bw_status_t bw_gatt_on_ctrl_write(bw_gatt_bridge_t *b, const uint8_t *data, size_t len) {
    if (!b || !data || len == 0u) {
        return BW_ERR_INVALID_ARG;
    }
    bw_ctrl_opcode_t op = (bw_ctrl_opcode_t)data[0];
    const uint8_t *arg = (len > 1u) ? (data + 1u) : NULL;
    size_t arg_len = (len > 1u) ? (len - 1u) : 0u;

    switch (op) {
        case BW_CTRL_GET_STATUS: {
            if (b->ble_ctrl_notify) {
                uint8_t status[BW_STATUS_PACKET_LEN];
                size_t slen = 0u;
                if (bw_gatt_encode_status(b, status, sizeof(status), &slen) == BW_OK) {
                    (void)b->ble_ctrl_notify(status, slen, b->cb_ctx);
                }
            }
            return BW_OK;
        }
        case BW_CTRL_SET_TARGET: {
            size_t copy_len = arg_len;
            if (copy_len >= BW_TARGET_NAME_MAX) {
                copy_len = BW_TARGET_NAME_MAX - 1u;
            }
            if (arg && copy_len > 0u) {
                memcpy(b->target, arg, copy_len);
            }
            b->target[copy_len] = '\0';
            if (b->ctrl_action) {
                b->ctrl_action(op, arg, arg_len, b->cb_ctx);
            }
            return BW_OK;
        }
        case BW_CTRL_RECONNECT:
            if (b->ctrl_action) {
                b->ctrl_action(op, arg, arg_len, b->cb_ctx);
            }
            return BW_OK;
        case BW_CTRL_RESET:
            b->tx_frames = 0u;
            b->rx_frames = 0u;
            b->err_count = 0u;
            bw_gatt_bridge_reset_parsers(b);
            if (b->ctrl_action) {
                b->ctrl_action(op, arg, arg_len, b->cb_ctx);
            }
            return BW_OK;
        case BW_CTRL_SET_OPTIONS:
            if (arg_len < 1u) {
                return BW_ERR_BAD_FRAME;
            }
            b->options = arg[0];
            if (b->mode == BW_MODE_RCX || b->mode == BW_MODE_IR_DUAL) {
                b->proto.rcx.echo.enabled = (b->options & BW_OPT_RCX_ECHO_SUPPRESS) != 0u;
                bw_rcx_echo_reset(&b->proto.rcx.echo);
            }
            if (b->ctrl_action) {
                b->ctrl_action(op, arg, arg_len, b->cb_ctx);
            }
            return BW_OK;
        default:
            return BW_ERR_BAD_FRAME;
    }
}
