/*
 * bw_bridge_sim_cli.c — Line-oriented stdin/stdout harness around the C11
 * Brickwright ESP32 bridge core so Node.js / Brickwright simulation tests can
 * execute the exact compiled C firmware framing & GATT logic end-to-end.
 *
 * Commands on stdin (one per line):
 *   INIT <ev3|nxt|rcx> <mtu>
 *   LINK <state_int> <rssi_int>
 *   BLE_RX <hex>
 *   HUB_RX <hex>
 *   FLUSH_RCX <ble|hub>
 *   CTRL_WRITE <hex>
 *   STATUS
 *
 * Emits lines on stdout:
 *   HUB_TX <hex>
 *   BLE_TX <hex>
 *   CTRL_TX <hex>
 *   OK <ret>
 */
#include "../core/bw_bridge_gatt.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_hex_line(const char *tag, const uint8_t *data, size_t len) {
    printf("%s ", tag);
    for (size_t i = 0; i < len; ++i) {
        printf("%02x", data[i]);
    }
    printf("\n");
    fflush(stdout);
}

static size_t parse_hex(const char *hex, uint8_t *out, size_t cap) {
    size_t n = 0;
    while (*hex && *(hex + 1) && n < cap) {
        while (*hex && isspace((unsigned char)*hex)) {
            hex++;
        }
        if (!*hex || !*(hex + 1)) {
            break;
        }
        char pair[3] = { hex[0], hex[1], '\0' };
        out[n++] = (uint8_t)strtoul(pair, NULL, 16);
        hex += 2;
    }
    return n;
}

static bool cli_ble_tx(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    print_hex_line("BLE_TX", chunk, len);
    return true;
}

static bool cli_ble_ctrl(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    print_hex_line("CTRL_TX", chunk, len);
    return true;
}

static bool cli_hub_write(const uint8_t *data, size_t len, void *ctx) {
    (void)ctx;
    print_hex_line("HUB_TX", data, len);
    return true;
}

int main(void) {
    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_EV3, cli_ble_tx, cli_ble_ctrl, cli_hub_write, NULL, NULL);

    char line[4096];
    uint8_t bin[1536];

    while (fgets(line, sizeof(line), stdin) != NULL) {
        if (strncmp(line, "INIT ", 5) == 0) {
            char mode_str[16] = { 0 };
            int mtu = 23;
            if (sscanf(line + 5, "%15s %d", mode_str, &mtu) >= 1) {
                bw_bridge_mode_t mode = BW_MODE_EV3;
                if (strcmp(mode_str, "nxt") == 0) {
                    mode = BW_MODE_NXT;
                } else if (strcmp(mode_str, "rcx") == 0) {
                    mode = BW_MODE_RCX;
                } else if (strcmp(mode_str, "pf") == 0) {
                    mode = BW_MODE_PF;
                } else if (strcmp(mode_str, "ir_dual") == 0) {
                    mode = BW_MODE_IR_DUAL;
                } else if (strcmp(mode_str, "rf24_ble_adv") == 0) {
                    mode = BW_MODE_RF24_BLE_ADV;
                } else if (strcmp(mode_str, "rf24_nrf24") == 0) {
                    mode = BW_MODE_RF24_NRF24;
                }
                bw_gatt_bridge_init(&bridge, mode, cli_ble_tx, cli_ble_ctrl,
                                    cli_hub_write, NULL, NULL);
                bw_gatt_bridge_set_mtu(&bridge, (uint16_t)mtu);
            }
            printf("OK 0\n");
            fflush(stdout);
        } else if (strncmp(line, "LINK ", 5) == 0) {
            int st = 0, rssi = 127;
            if (sscanf(line + 5, "%d %d", &st, &rssi) == 2) {
                bw_gatt_bridge_set_link_state(&bridge, (bw_link_state_t)st, (int8_t)rssi);
            }
            printf("OK 0\n");
            fflush(stdout);
        } else if (strncmp(line, "BLE_RX ", 7) == 0) {
            size_t len = parse_hex(line + 7, bin, sizeof(bin));
            int n = bw_gatt_on_ble_rx(&bridge, bin, len);
            printf("OK %d\n", n);
            fflush(stdout);
        } else if (strncmp(line, "HUB_RX ", 7) == 0) {
            size_t len = parse_hex(line + 7, bin, sizeof(bin));
            int n = bw_gatt_on_hub_rx(&bridge, bin, len);
            printf("OK %d\n", n);
            fflush(stdout);
        } else if (strncmp(line, "FLUSH_RCX ", 10) == 0) {
            bool from_hub = strncmp(line + 10, "hub", 3) == 0;
            int n = bw_gatt_flush_rcx(&bridge, from_hub);
            printf("OK %d\n", n);
            fflush(stdout);
        } else if (strncmp(line, "CTRL_WRITE ", 11) == 0) {
            size_t len = parse_hex(line + 11, bin, sizeof(bin));
            bw_status_t st = bw_gatt_on_ctrl_write(&bridge, bin, len);
            printf("OK %d\n", (int)st);
            fflush(stdout);
        } else if (strncmp(line, "STATUS", 6) == 0) {
            uint8_t status[BW_STATUS_PACKET_LEN];
            size_t slen = 0;
            bw_gatt_encode_status(&bridge, status, sizeof(status), &slen);
            print_hex_line("CTRL_TX", status, slen);
            printf("OK 0\n");
            fflush(stdout);
        }
    }
    return 0;
}
