/*
 * test_core.c — Host C11 unit tests for Brickwright ESP32 bridge protocol core.
 */
#include "../core/bw_bridge_ev3.h"
#include "../core/bw_bridge_gatt.h"
#include "../core/bw_bridge_nxt.h"
#include "../core/bw_bridge_pf.h"
#include "../core/bw_bridge_rcx.h"
#include "../core/bw_bridge_rf24.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t last_hub_tx[1024];
    size_t  last_hub_tx_len;
    size_t  hub_tx_count;

    uint8_t ble_rx_stream[2048];
    size_t  ble_rx_len;
    size_t  ble_notify_chunks;
    size_t  max_chunk_seen;

    uint8_t last_ctrl[64];
    size_t  last_ctrl_len;
    size_t  ctrl_notify_count;

    bw_ctrl_opcode_t last_ctrl_op;
    size_t           ctrl_action_count;
} test_sink_t;

static bool sink_ble_tx(const uint8_t *chunk, size_t len, void *ctx) {
    test_sink_t *s = (test_sink_t *)ctx;
    assert(s->ble_rx_len + len <= sizeof(s->ble_rx_stream));
    memcpy(s->ble_rx_stream + s->ble_rx_len, chunk, len);
    s->ble_rx_len += len;
    s->ble_notify_chunks++;
    if (len > s->max_chunk_seen) {
        s->max_chunk_seen = len;
    }
    return true;
}

static bool sink_ble_ctrl(const uint8_t *chunk, size_t len, void *ctx) {
    test_sink_t *s = (test_sink_t *)ctx;
    assert(len <= sizeof(s->last_ctrl));
    memcpy(s->last_ctrl, chunk, len);
    s->last_ctrl_len = len;
    s->ctrl_notify_count++;
    return true;
}

static bool sink_hub_write(const uint8_t *data, size_t len, void *ctx) {
    test_sink_t *s = (test_sink_t *)ctx;
    assert(len <= sizeof(s->last_hub_tx));
    memcpy(s->last_hub_tx, data, len);
    s->last_hub_tx_len = len;
    s->hub_tx_count++;
    return true;
}

static void sink_ctrl_action(bw_ctrl_opcode_t op,
                             const uint8_t *arg,
                             size_t arg_len,
                             void *ctx) {
    (void)arg;
    (void)arg_len;
    test_sink_t *s = (test_sink_t *)ctx;
    s->last_ctrl_op = op;
    s->ctrl_action_count++;
}

static void test_ev3_framing_and_chunking(void) {
    test_sink_t sink;
    memset(&sink, 0, sizeof(sink));

    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_EV3, sink_ble_tx, sink_ble_ctrl,
                        sink_hub_write, sink_ctrl_action, &sink);
    bw_gatt_bridge_set_mtu(&bridge, 23u); /* 20-byte BLE chunk limit */
    assert(bw_gatt_max_chunk(&bridge) == 20u);

    /* Build a 28-byte EV3 direct command (larger than 20-byte ATT payload). */
    uint8_t payload[26];
    payload[0] = 0x01; /* msg counter lo */
    payload[1] = 0x00; /* msg counter hi */
    payload[2] = BW_EV3_CMD_DIRECT_NO_REPLY;
    for (size_t i = 3; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)(0xA0u + i);
    }

    uint8_t frame[64];
    size_t frame_len = 0;
    assert(bw_ev3_encode_frame(payload, sizeof(payload), frame, sizeof(frame), &frame_len) == BW_OK);
    assert(frame_len == 28u);

    /* Feed fragmented BLE writes: 5 bytes, then 11 bytes, then remaining 12 bytes. */
    assert(bw_gatt_on_ble_rx(&bridge, frame, 5u) == 0);
    assert(bw_gatt_on_ble_rx(&bridge, frame + 5u, 11u) == 0);
    assert(bw_gatt_on_ble_rx(&bridge, frame + 16u, 12u) == 1);
    assert(sink.hub_tx_count == 1u);
    assert(sink.last_hub_tx_len == 28u);
    assert(memcmp(sink.last_hub_tx, frame, 28u) == 0);
    assert(bridge.tx_frames == 1u);

    /* Simulate EV3 reply (25 bytes -> must be split into 20 + 5 BLE notifications). */
    uint8_t reply_payload[23];
    reply_payload[0] = 0x01;
    reply_payload[1] = 0x00;
    reply_payload[2] = BW_EV3_REPLY_DIRECT_OK;
    for (size_t i = 3; i < sizeof(reply_payload); ++i) {
        reply_payload[i] = (uint8_t)(0x10u + i);
    }
    uint8_t reply_frame[64];
    size_t reply_len = 0;
    assert(bw_ev3_encode_frame(reply_payload, sizeof(reply_payload),
                               reply_frame, sizeof(reply_frame), &reply_len) == BW_OK);
    assert(reply_len == 25u);

    /* Prefix with 1 garbage byte 0x00 to verify parser resyncs. */
    uint8_t noisy[65];
    noisy[0] = 0x00u; /* invalid len_lo when paired with 0x17 -> 0x1700 > 1024 -> resync! */
    memcpy(noisy + 1u, reply_frame, reply_len);
    assert(bw_gatt_on_hub_rx(&bridge, noisy, reply_len + 1u) == 1);
    assert(sink.ble_notify_chunks == 2u);
    assert(sink.max_chunk_seen == 20u);
    assert(sink.ble_rx_len == 25u);
    assert(memcmp(sink.ble_rx_stream, reply_frame, 25u) == 0);
    assert(bridge.rx_frames == 1u);
    assert(bridge.err_count == 1u); /* counted the resync garbage byte */

    printf("  [PASS] test_ev3_framing_and_chunking\n");
}

static void test_nxt_framing_and_keepalive(void) {
    test_sink_t sink;
    memset(&sink, 0, sizeof(sink));

    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_NXT, sink_ble_tx, sink_ble_ctrl,
                        sink_hub_write, sink_ctrl_action, &sink);
    bw_gatt_bridge_set_mtu(&bridge, 247u); /* iPadOS negotiated MTU */
    assert(bw_gatt_max_chunk(&bridge) == 244u);

    uint8_t ka[8];
    size_t ka_len = 0;
    assert(bw_nxt_build_keepalive(ka, sizeof(ka), &ka_len) == BW_OK);
    assert(ka_len == 4u);
    assert(ka[0] == 0x02u && ka[1] == 0x00u && ka[2] == 0x80u && ka[3] == 0x0Du);

    /* Send GET_BATTERY_LEVEL [0x02, 0x00, 0x00, 0x0B] 1 byte at a time. */
    const uint8_t get_batt[4] = { 0x02u, 0x00u, 0x00u, 0x0Bu };
    for (size_t i = 0; i < sizeof(get_batt); ++i) {
        int n = bw_gatt_on_ble_rx(&bridge, &get_batt[i], 1u);
        assert(n == (i == 3u ? 1 : 0));
    }
    assert(sink.hub_tx_count == 1u);
    assert(memcmp(sink.last_hub_tx, get_batt, 4u) == 0);

    /* NXT battery reply: [0x05, 0x00, 0x02, 0x0B, 0x00, 0x34, 0x21] (8500 mV). */
    const uint8_t batt_reply[7] = { 0x05u, 0x00u, 0x02u, 0x0Bu, 0x00u, 0x34u, 0x21u };
    assert(bw_gatt_on_hub_rx(&bridge, batt_reply, sizeof(batt_reply)) == 1);
    assert(sink.ble_notify_chunks == 1u);
    assert(sink.ble_rx_len == 7u);
    assert(memcmp(sink.ble_rx_stream, batt_reply, 7u) == 0);

    printf("  [PASS] test_nxt_framing_and_keepalive\n");
}

static void test_rcx_codec_and_echo_suppression(void) {
    test_sink_t sink;
    memset(&sink, 0, sizeof(sink));

    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_RCX, sink_ble_tx, sink_ble_ctrl,
                        sink_hub_write, sink_ctrl_action, &sink);

    /* Encode RCX ALIVE (0x10) -> 55 FF 00 10 EF 10 EF */
    const uint8_t alive_op[1] = { 0x10u };
    uint8_t wire[32];
    size_t wire_len = 0;
    assert(bw_rcx_encode_frame(alive_op, 1u, wire, sizeof(wire), &wire_len) == BW_OK);
    const uint8_t expected_alive[7] = { 0x55u, 0xFFu, 0x00u, 0x10u, 0xEFu, 0x10u, 0xEFu };
    assert(wire_len == 7u);
    assert(memcmp(wire, expected_alive, 7u) == 0);

    /* Reject forbidden opcodes 0x55, 0xFF, 0x00. */
    const uint8_t bad_op[1] = { 0x55u };
    assert(bw_rcx_encode_frame(bad_op, 1u, wire, sizeof(wire), &wire_len) == BW_ERR_BAD_FRAME);

    /* Reject bad complement and bad checksum. */
    uint8_t bad_comp[7] = { 0x55u, 0xFFu, 0x00u, 0x10u, 0xEEu, 0x10u, 0xEFu };
    assert(bw_rcx_validate_wire(bad_comp, sizeof(bad_comp)) == BW_ERR_COMPLEMENT);
    uint8_t bad_ck[7] = { 0x55u, 0xFFu, 0x00u, 0x10u, 0xEFu, 0x11u, 0xEEu };
    assert(bw_rcx_validate_wire(bad_ck, sizeof(bad_ck)) == BW_ERR_CHECKSUM);

    /* Send ALIVE from BLE client -> bridge -> hub (records echo). */
    assert(bw_gatt_on_ble_rx(&bridge, expected_alive, 7u) == 0);
    assert(bw_gatt_flush_rcx(&bridge, false) == 1);
    assert(sink.hub_tx_count == 1u);
    assert(sink.last_hub_tx_len == 7u);

    /* Hub IR receiver hears the 7-byte local echo followed by RCX reply 0xEF (55 FF 00 EF 10 EF 10). */
    uint8_t reply_wire[16];
    size_t reply_wire_len = 0;
    const uint8_t reply_op[1] = { 0xEFu };
    assert(bw_rcx_encode_frame(reply_op, 1u, reply_wire, sizeof(reply_wire), &reply_wire_len) == BW_OK);

    uint8_t combined_rx[32];
    memcpy(combined_rx, expected_alive, 7u);
    memcpy(combined_rx + 7u, reply_wire, reply_wire_len);

    assert(bw_gatt_on_hub_rx(&bridge, combined_rx, 7u + reply_wire_len) == 0);
    assert(bw_gatt_flush_rcx(&bridge, true) == 1);
    assert(bridge.proto.rcx.echo.echoed_dropped == 7u);
    assert(sink.ble_rx_len == reply_wire_len);
    assert(memcmp(sink.ble_rx_stream, reply_wire, reply_wire_len) == 0);

    /* Decode back to payload. */
    uint8_t decoded[8];
    size_t decoded_len = 0;
    assert(bw_rcx_decode_frame(sink.ble_rx_stream, sink.ble_rx_len,
                               decoded, sizeof(decoded), &decoded_len) == BW_OK);
    assert(decoded_len == 1u && decoded[0] == 0xEFu);

    printf("  [PASS] test_rcx_codec_and_echo_suppression\n");
}

static void test_ctrl_characteristic_and_status(void) {
    test_sink_t sink;
    memset(&sink, 0, sizeof(sink));

    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_EV3, sink_ble_tx, sink_ble_ctrl,
                        sink_hub_write, sink_ctrl_action, &sink);
    bw_gatt_bridge_set_mtu(&bridge, 185u);
    bw_gatt_bridge_set_link_state(&bridge, BW_LINK_CONNECTED, -58);

    assert(sink.ctrl_notify_count == 1u);
    assert(sink.last_ctrl_len == BW_STATUS_PACKET_LEN);
    assert(sink.last_ctrl[0] == BW_BRIDGE_PROTO_VERSION);
    assert(sink.last_ctrl[1] == BW_MODE_EV3);
    assert(sink.last_ctrl[2] == BW_LINK_CONNECTED);
    assert((int8_t)sink.last_ctrl[3] == -58);
    assert((uint16_t)(sink.last_ctrl[4] | (sink.last_ctrl[5] << 8)) == 185u);

    /* SET_TARGET "EV3-Lab" */
    const uint8_t set_target[] = { BW_CTRL_SET_TARGET, 'E', 'V', '3', '-', 'L', 'a', 'b' };
    assert(bw_gatt_on_ctrl_write(&bridge, set_target, sizeof(set_target)) == BW_OK);
    assert(strcmp(bridge.target, "EV3-Lab") == 0);
    assert(sink.last_ctrl_op == BW_CTRL_SET_TARGET);

    /* GET_STATUS triggers notification */
    const uint8_t get_status[] = { BW_CTRL_GET_STATUS };
    assert(bw_gatt_on_ctrl_write(&bridge, get_status, sizeof(get_status)) == BW_OK);
    assert(sink.ctrl_notify_count == 2u);

    /* RESET clears counters */
    bridge.tx_frames = 9u;
    bridge.rx_frames = 7u;
    bridge.err_count = 3u;
    const uint8_t reset_cmd[] = { BW_CTRL_RESET };
    assert(bw_gatt_on_ctrl_write(&bridge, reset_cmd, sizeof(reset_cmd)) == BW_OK);
    assert(bridge.tx_frames == 0u && bridge.rx_frames == 0u && bridge.err_count == 0u);

    printf("  [PASS] test_ctrl_characteristic_and_status\n");
}

static void test_pf_ir_codec_pulses_and_dual_ir(void) {
    /* 1. Verify Combo Direct, Single PWM, Single CST, Combo PWM, Extended + LRC */
    uint16_t cd = bw_pf_encode_combo_direct(0u, true, BW_PF_DIRECT_FWD, BW_PF_DIRECT_REV);
    assert(bw_pf_verify_lrc(cd));
    bw_pf_decoded_t d;
    assert(bw_pf_decode(cd, &d) == BW_OK);
    assert(d.channel == 0u && !d.escape && d.toggle && d.mode == BW_PF_MODE_COMBO_DIRECT);
    assert((d.data & 0x03u) == BW_PF_DIRECT_FWD);
    assert(((d.data >> 2) & 0x03u) == BW_PF_DIRECT_REV);

    uint16_t sp = bw_pf_encode_single_pwm(2u, false, BW_PF_OUT_BLUE, BW_PF_PWM_FWD_5);
    assert(bw_pf_decode(sp, &d) == BW_OK);
    assert(d.channel == 2u && !d.escape && !d.toggle && d.mode == BW_PF_MODE_SINGLE_PWM_B);
    assert(d.data == BW_PF_PWM_FWD_5);

    uint16_t sc = bw_pf_encode_single_cst(1u, true, BW_PF_OUT_RED, 0x04u);
    assert(bw_pf_decode(sc, &d) == BW_OK);
    assert(d.channel == 1u && d.mode == BW_PF_MODE_SINGLE_CST_A && d.data == 0x04u);

    uint16_t cp = bw_pf_encode_combo_pwm(3u, false, BW_PF_PWM_FWD_7, BW_PF_PWM_REV_3);
    assert(bw_pf_decode(cp, &d) == BW_OK);
    assert(d.channel == 3u && d.escape && d.pwm_a == BW_PF_PWM_FWD_7 && d.pwm_b == BW_PF_PWM_REV_3);

    uint16_t ex = bw_pf_encode_extended(0u, false, 0x01u);
    assert(bw_pf_decode(ex, &d) == BW_OK);
    assert(d.mode == BW_PF_MODE_EXTENDED && d.data == 0x01u);

    /* Corrupt LRC must fail */
    assert(!bw_pf_verify_lrc((uint16_t)(cp ^ 0x0001u)));
    assert(bw_pf_decode((uint16_t)(cp ^ 0x0001u), &d) == BW_ERR_CHECKSUM);

    /* 2. Verify 38 kHz 18-pulse RMT encode/decode round-trip (with +-40 us jitter) */
    bw_pf_pulse_t pulses[BW_PF_PULSE_COUNT];
    assert(bw_pf_encode_pulses(cp, pulses) == BW_OK);
    assert(pulses[0].mark_us == BW_PF_MARK_US && pulses[0].space_us == BW_PF_START_SPACE_US);
    assert(pulses[17].mark_us == BW_PF_MARK_US && pulses[17].space_us == BW_PF_STOP_SPACE_US);
    pulses[3].space_us = (uint16_t)(pulses[3].space_us + 35u); /* simulate TSOP jitter */
    uint16_t decoded_word = 0u;
    assert(bw_pf_decode_pulses(pulses, &decoded_word) == BW_OK);
    assert(decoded_word == cp);

    /* 3. Verify 5-frame anti-collision repeat delays */
    assert(bw_pf_repeat_delay_ms(0u, 0u) == 64u);
    assert(bw_pf_repeat_delay_ms(3u, 0u) == 16u);
    assert(bw_pf_repeat_delay_ms(1u, 1u) == 80u);
    assert(bw_pf_repeat_delay_ms(1u, 3u) == 128u);

    /* 4. Dual-mode IR bridge handles BOTH PF (0xA5) and RCX (55 FF 00) on one ESP32 */
    test_sink_t sink;
    memset(&sink, 0, sizeof(sink));
    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_IR_DUAL, sink_ble_tx, sink_ble_ctrl,
                        sink_hub_write, sink_ctrl_action, &sink);

    uint8_t pf_ble[BW_PF_BLE_FRAME_LEN];
    assert(bw_pf_encode_ble_frame(cp, 5u, pf_ble) == BW_OK);
    assert(bw_gatt_on_ble_rx(&bridge, pf_ble, sizeof(pf_ble)) == 1);
    assert(sink.hub_tx_count == 1u && sink.last_hub_tx_len == 4u);
    assert(memcmp(sink.last_hub_tx, pf_ble, 4u) == 0);

    const uint8_t rcx_alive[7] = { 0x55u, 0xFFu, 0x00u, 0x10u, 0xEFu, 0x10u, 0xEFu };
    assert(bw_gatt_on_ble_rx(&bridge, rcx_alive, sizeof(rcx_alive)) == 0);
    assert(bw_gatt_flush_rcx(&bridge, false) == 1);
    assert(sink.hub_tx_count == 2u && sink.last_hub_tx_len == 7u);
    assert(memcmp(sink.last_hub_tx, rcx_alive, 7u) == 0);

    printf("  [PASS] test_pf_ir_codec_pulses_and_dual_ir\n");
}

static void test_rf24_mould_king_and_xn297(void) {
    /* 1. Mould King 4.0 & 6.0 BLE-Adv ManufacturerData (0xFFF0) encoder */
    uint8_t mk4_conn[8];
    bw_mk4_build_connect(mk4_conn);
    uint8_t adv[BW_MK_ADV_STRUCT_LEN];
    assert(bw_mk_build_ble_adv(mk4_conn, sizeof(mk4_conn), adv) == BW_OK);
    assert(adv[0] == 27u && adv[1] == 0xFFu && adv[2] == 0xF0u && adv[3] == 0xFFu);

    const int8_t mk4_spd[4] = { 7, -5, 0, 3 };
    uint8_t mk4_ch[8];
    bw_mk4_build_channels(mk4_spd, mk4_ch);
    assert(mk4_ch[0] == 0x7Du && mk4_ch[3] == 0xF3u && mk4_ch[4] == 0x8Bu);
    uint8_t adv2[BW_MK_ADV_STRUCT_LEN];
    assert(bw_mk_build_ble_adv(mk4_ch, sizeof(mk4_ch), adv2) == BW_OK);
    assert(memcmp(adv + 4u, adv2 + 4u, BW_MK_ADV_DATA_LEN) != 0);

    const int8_t mk6_spd[6] = { 7, 0, -7, 2, -2, 4 };
    uint8_t mk6_ch[10];
    bw_mk6_build_channels(1u, mk6_spd, mk6_ch);
    assert(mk6_ch[0] == 0x62u && mk6_ch[3] == 0xF0u && mk6_ch[4] == 0x80u && mk6_ch[5] == 0x10u);
    assert(bw_mk_build_ble_adv(mk6_ch, sizeof(mk6_ch), adv2) == BW_OK);

    /* 2. XN297 / BK2425 / nRF24L01+ 2.4 GHz GFSK encode/decode round-trip */
    const uint8_t addr[BW_XN297_ADDR_LEN] = { 0xC1u, 0xC2u, 0xC3u, 0xC4u, 0xC5u };
    const uint8_t payload[8] = { 0x12u, 0x34u, 0x56u, 0x78u, 0x9Au, 0xBCu, 0xDEu, 0xF0u };
    uint8_t pkt[BW_XN297_MAX_PACKET];
    size_t pkt_len = 0u;
    assert(bw_xn297_encode_packet(addr, payload, sizeof(payload), pkt, sizeof(pkt), &pkt_len) == BW_OK);
    assert(pkt_len == 5u + 8u + 2u);

    uint8_t dec_addr[BW_XN297_ADDR_LEN];
    uint8_t dec_payload[16];
    size_t dec_len = 0u;
    assert(bw_xn297_decode_packet(pkt, pkt_len, dec_addr, dec_payload, sizeof(dec_payload), &dec_len) == BW_OK);
    assert(dec_len == sizeof(payload));
    assert(memcmp(dec_addr, addr, BW_XN297_ADDR_LEN) == 0);
    assert(memcmp(dec_payload, payload, sizeof(payload)) == 0);

    /* Flip 1 bit in XN297 packet -> must fail CRC */
    pkt[6] ^= 0x04u;
    assert(bw_xn297_decode_packet(pkt, pkt_len, dec_addr, dec_payload, sizeof(dec_payload), &dec_len) == BW_ERR_CHECKSUM);

    /* 3. RF24 BLE GATT streaming envelope [0xB5, subcmd, len, payload...] */
    test_sink_t sink;
    memset(&sink, 0, sizeof(sink));
    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_RF24_BLE_ADV, sink_ble_tx, sink_ble_ctrl,
                        sink_hub_write, sink_ctrl_action, &sink);

    uint8_t rf_ble[32];
    size_t rf_ble_len = 0u;
    assert(bw_rf24_encode_ble_frame(BW_RF24_CMD_MK4_CHANNELS, (const uint8_t *)mk4_spd, 4u,
                                    rf_ble, sizeof(rf_ble), &rf_ble_len) == BW_OK);
    assert(rf_ble_len == 7u);
    assert(bw_gatt_on_ble_rx(&bridge, rf_ble, 3u) == 0);
    assert(bw_gatt_on_ble_rx(&bridge, rf_ble + 3u, 4u) == 1);
    assert(sink.hub_tx_count == 1u && sink.last_hub_tx_len == 7u);

    printf("  [PASS] test_rf24_mould_king_and_xn297\n");
}

static void test_rf24_nrf24_twoway_gatt(void) {
    test_sink_t sink;
    memset(&sink, 0, sizeof(sink));
    bw_gatt_bridge_t bridge;
    bw_gatt_bridge_init(&bridge, BW_MODE_RF24_NRF24, sink_ble_tx, sink_ble_ctrl,
                        sink_hub_write, sink_ctrl_action, &sink);
    bw_gatt_bridge_set_mtu(&bridge, 23u); /* 20-byte ATT payload limit */

    /* Client -> air TX (channel 76 + 5B addr + 4B payload = 10B) */
    const uint8_t tx_payload[10] = {
        76u, 0xC1u, 0xC2u, 0xC3u, 0xC4u, 0xC5u, 0xDEu, 0xADu, 0xBEu, 0xEFu
    };
    uint8_t tx_frame[32];
    size_t tx_len = 0u;
    assert(bw_rf24_encode_ble_frame(BW_RF24_CMD_XN297_TX, tx_payload, sizeof(tx_payload),
                                    tx_frame, sizeof(tx_frame), &tx_len) == BW_OK);
    assert(bw_gatt_on_ble_rx(&bridge, tx_frame, tx_len) == 1);
    assert(sink.hub_tx_count == 1u && sink.last_hub_tx_len == tx_len);

    /* Air -> client RX (channel 76 + 5B addr + 18B payload = 24B -> 27B total, chunks 20 + 7) */
    uint8_t rx_payload[24];
    rx_payload[0] = 76u;
    memcpy(rx_payload + 1, tx_payload + 1, 5u);
    for (size_t i = 0; i < 18u; ++i) {
        rx_payload[6u + i] = (uint8_t)(0xA0u + i);
    }
    uint8_t rx_frame[48];
    size_t rx_len = 0u;
    assert(bw_rf24_encode_ble_frame(BW_RF24_CMD_XN297_RX, rx_payload, sizeof(rx_payload),
                                    rx_frame, sizeof(rx_frame), &rx_len) == BW_OK);
    assert(rx_len == 27u);
    assert(bw_gatt_on_hub_rx(&bridge, rx_frame, rx_len) == 1);
    assert(sink.ble_notify_chunks == 2u);
    assert(sink.ble_rx_len == rx_len);
    assert(memcmp(sink.ble_rx_stream, rx_frame, rx_len) == 0);
    assert(bridge.tx_frames == 1u && bridge.rx_frames == 1u && bridge.err_count == 0u);

    printf("  [PASS] test_rf24_nrf24_twoway_gatt\n");
}

int main(void) {
    printf("Running Brickwright ESP32 bridge core tests...\n");
    test_ev3_framing_and_chunking();
    test_nxt_framing_and_keepalive();
    test_rcx_codec_and_echo_suppression();
    test_ctrl_characteristic_and_status();
    test_pf_ir_codec_pulses_and_dual_ir();
    test_rf24_mould_king_and_xn297();
    test_rf24_nrf24_twoway_gatt();
    printf("All C11 core tests passed!\n");
    return 0;
}
