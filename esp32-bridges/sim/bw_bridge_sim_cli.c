/*
 * bw_bridge_sim_cli.c — Line-oriented stdin/stdout harness around the C11
 * Brickwright ESP32 bridge core so Node.js / Brickwright simulation tests can
 * execute the exact compiled C firmware framing & GATT logic end-to-end.
 *
 * Commands on stdin (one per line):
 *   INIT <ev3|nxt|rcx|pf|ir_dual|rf24_ble_adv|rf24_nrf24> <mtu>
 *   LINK <state_int> <rssi_int>
 *   BLE_RX <hex>
 *   HUB_RX <hex>
 *   FLUSH_RCX <ble|hub>
 *   CTRL_WRITE <hex>
 *   STATUS
 *   PF_TIMING <ch>
 *   PF_PULSES <word_hex>
 *   MK4_ADV <s0> <s1> <s2> <s3>
 *   MK6_ADV <mod> <s0> <s1> <s2> <s3> <s4> <s5>
 *   XN297_ENCODE <addr_hex> <payload_hex>
 *   XN297_DECODE <pkt_hex>
 *
 * Emits lines on stdout:
 *   HUB_TX <hex>
 *   BLE_TX <hex>
 *   CTRL_TX <hex>
 *   PF_DELAYS <d0> <d1> <d2> <d3> <d4>
 *   PF_WORD <hex> <pulse_count>
 *   MK_ADV <hex>
 *   XN_PKT <hex>
 *   XN_DEC <addr_hex> <payload_hex>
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
        } else if (strncmp(line, "PF_TIMING ", 10) == 0) {
            int ch = 0;
            if (sscanf(line + 10, "%d", &ch) == 1) {
                printf("PF_DELAYS %u %u %u %u %u\n",
                       (unsigned)bw_pf_repeat_delay_ms((uint8_t)ch, 0u),
                       (unsigned)bw_pf_repeat_delay_ms((uint8_t)ch, 1u),
                       (unsigned)bw_pf_repeat_delay_ms((uint8_t)ch, 2u),
                       (unsigned)bw_pf_repeat_delay_ms((uint8_t)ch, 3u),
                       (unsigned)bw_pf_repeat_delay_ms((uint8_t)ch, 4u));
            }
            printf("OK 0\n");
            fflush(stdout);
        } else if (strncmp(line, "PF_PULSES ", 10) == 0) {
            unsigned int word_u = 0;
            if (sscanf(line + 10, "%x", &word_u) == 1) {
                bw_pf_pulse_t pulses[BW_PF_PULSE_COUNT];
                uint16_t decoded = 0;
                bw_status_t st = bw_pf_encode_pulses((uint16_t)word_u, pulses);
                if (st == BW_OK) {
                    st = bw_pf_decode_pulses(pulses, &decoded);
                }
                if (st == BW_OK) {
                    printf("PF_WORD %04x %u\n", (unsigned)decoded, (unsigned)BW_PF_PULSE_COUNT);
                }
                printf("OK %d\n", (int)st);
                fflush(stdout);
            } else {
                printf("OK -1\n");
                fflush(stdout);
            }
        } else if (strncmp(line, "MK4_ADV ", 8) == 0) {
            int s0 = 0, s1 = 0, s2 = 0, s3 = 0;
            if (sscanf(line + 8, "%d %d %d %d", &s0, &s1, &s2, &s3) == 4) {
                int8_t speeds[4] = { (int8_t)s0, (int8_t)s1, (int8_t)s2, (int8_t)s3 };
                uint8_t tele[8];
                uint8_t adv[BW_MK_ADV_STRUCT_LEN];
                bw_mk4_build_channels(speeds, tele);
                bw_status_t st = bw_mk_build_ble_adv(tele, sizeof(tele), adv);
                if (st == BW_OK) {
                    print_hex_line("MK_ADV", adv, sizeof(adv));
                }
                printf("OK %d\n", (int)st);
                fflush(stdout);
            } else {
                printf("OK -1\n");
                fflush(stdout);
            }
        } else if (strncmp(line, "MK6_ADV ", 8) == 0) {
            int mod = 0, s0 = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0, s5 = 0;
            if (sscanf(line + 8, "%d %d %d %d %d %d %d", &mod, &s0, &s1, &s2, &s3, &s4, &s5) == 7) {
                int8_t speeds[6] = {
                    (int8_t)s0, (int8_t)s1, (int8_t)s2, (int8_t)s3, (int8_t)s4, (int8_t)s5
                };
                uint8_t tele[10];
                uint8_t adv[BW_MK_ADV_STRUCT_LEN];
                bw_mk6_build_channels((uint8_t)mod, speeds, tele);
                bw_status_t st = bw_mk_build_ble_adv(tele, sizeof(tele), adv);
                if (st == BW_OK) {
                    print_hex_line("MK_ADV", adv, sizeof(adv));
                }
                printf("OK %d\n", (int)st);
                fflush(stdout);
            } else {
                printf("OK -1\n");
                fflush(stdout);
            }
        } else if (strncmp(line, "XN297_ENCODE ", 13) == 0) {
            char addr_hex[32] = { 0 };
            char pay_hex[256] = { 0 };
            if (sscanf(line + 13, "%31s %255s", addr_hex, pay_hex) == 2) {
                uint8_t addr[BW_XN297_ADDR_LEN];
                uint8_t pay[BW_XN297_MAX_PAYLOAD];
                uint8_t pkt[BW_XN297_MAX_PACKET];
                size_t alen = parse_hex(addr_hex, addr, sizeof(addr));
                size_t plen = parse_hex(pay_hex, pay, sizeof(pay));
                size_t out_len = 0;
                bw_status_t st = (alen == BW_XN297_ADDR_LEN)
                                     ? bw_xn297_encode_packet(addr, pay, plen, pkt, sizeof(pkt), &out_len)
                                     : BW_ERR_BAD_FRAME;
                if (st == BW_OK) {
                    print_hex_line("XN_PKT", pkt, out_len);
                }
                printf("OK %d\n", (int)st);
                fflush(stdout);
            } else {
                printf("OK -1\n");
                fflush(stdout);
            }
        } else if (strncmp(line, "XN297_DECODE ", 13) == 0) {
            size_t len = parse_hex(line + 13, bin, sizeof(bin));
            uint8_t addr[BW_XN297_ADDR_LEN];
            uint8_t pay[BW_XN297_MAX_PAYLOAD];
            size_t plen = 0;
            bw_status_t st = bw_xn297_decode_packet(bin, len, addr, pay, sizeof(pay), &plen);
            if (st == BW_OK) {
                printf("XN_DEC ");
                for (size_t i = 0; i < BW_XN297_ADDR_LEN; ++i) {
                    printf("%02x", addr[i]);
                }
                printf(" ");
                for (size_t i = 0; i < plen; ++i) {
                    printf("%02x", pay[i]);
                }
                printf("\n");
            }
            printf("OK %d\n", (int)st);
            fflush(stdout);
        }
    }
    return 0;
}
