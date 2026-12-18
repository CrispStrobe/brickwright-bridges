/**
 * esp32-bridge-sim.test.mjs — End-to-end Brickwright ScratchLink BLE simulation
 * tests executing the compiled C11 ESP32 bridge firmware core against virtual
 * EV3, NXT, and RCX hubs.
 */
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  BW_GATT,
  SimulatedEv3Hub,
  SimulatedNrf24Receiver,
  SimulatedNxtHub,
  SimulatedPfReceiver,
  SimulatedRcxHub,
  SimulatedRf24Air,
  VirtualEsp32Bridge,
  parseStatusPacket,
} from './virtual-esp32-bridge.mjs';

test('EV3 over BLE GATT at 20-byte minimum ATT MTU chunks and reassembles cleanly', async (t) => {
  const hub = new SimulatedEv3Hub();
  const bridge = new VirtualEsp32Bridge({ mode: 'ev3', mtu: 23, hub });
  await bridge.start();
  t.after(() => bridge.stop());

  // 1. Discover & connect via ScratchLink BLE JSON-RPC
  await bridge.dispatch({
    id: 1,
    method: 'discover',
    params: { filters: [{ services: [BW_GATT.SERVICE_UUID] }] },
  });
  const discovered = bridge.drainNotifications();
  assert.equal(discovered.length, 1);
  assert.equal(discovered[0].method, 'didDiscoverPeripheral');
  assert.equal(discovered[0].params.name, 'BW-EV3-SIM0');

  const conn = await bridge.dispatch({
    id: 2,
    method: 'connect',
    params: { peripheralId: discovered[0].params.peripheralId },
  });
  assert.equal(conn.result, null);

  await bridge.dispatch({
    id: 3,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
  });

  // 2. Write a 30-byte EV3 direct command (requires 20 + 10 BLE writes)
  const payload = Buffer.alloc(28);
  payload[0] = 0x2a; // msg counter lo
  payload[1] = 0x00; // msg counter hi
  payload[2] = 0x00; // DIRECT_COMMAND_REPLY
  for (let i = 3; i < payload.length; i++) payload[i] = i;
  const ev3Frame = Buffer.alloc(30);
  ev3Frame.writeUInt16LE(payload.length, 0);
  payload.copy(ev3Frame, 2);

  await bridge.dispatch({
    id: 4,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: ev3Frame.toString('base64'),
      encoding: 'base64',
    },
  });

  // 3. Verify hub received exact 30-byte EV3 frame and reply was chunked at 20 bytes
  assert.equal(hub.received.length, 1);
  assert.deepEqual(hub.received[0], ev3Frame);

  const chunks = bridge.drainNotifications(BW_GATT.CHAR_TX_UUID);
  assert.equal(chunks.length, 2, '27-byte EV3 reply should arrive as 20 + 7 BLE chunks');
  assert.equal(chunks[0].length, 20);
  assert.equal(chunks[1].length, 7);

  const reply = Buffer.concat(chunks);
  assert.equal(reply.readUInt16LE(0), 25);
  assert.equal(reply[2], 0x2a);
  assert.equal(reply[3], 0x00);
  assert.equal(reply[4], 0x02); // DIRECT_REPLY_OK
});

test('NXT over BLE GATT at iPadOS 247-byte MTU returns battery level and control status', async (t) => {
  const hub = new SimulatedNxtHub({ batteryMv: 8450 });
  const bridge = new VirtualEsp32Bridge({ mode: 'nxt', mtu: 247, hub });
  await bridge.start();
  t.after(() => bridge.stop());

  await bridge.dispatch({
    id: 1,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
  });
  await bridge.dispatch({
    id: 2,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_CTRL_UUID },
  });

  // Send NXT GET_BATTERY_LEVEL [0x02, 0x00, 0x00, 0x0B]
  const req = Buffer.from([0x02, 0x00, 0x00, 0x0b]);
  await bridge.dispatch({
    id: 3,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: req.toString('base64'),
    },
  });

  const chunks = bridge.drainNotifications(BW_GATT.CHAR_TX_UUID);
  assert.equal(chunks.length, 1);
  const reply = chunks[0];
  assert.equal(reply.readUInt16LE(0), 5);
  assert.equal(reply[2], 0x02); // NXT reply
  assert.equal(reply[3], 0x0b); // GET_BATTERY_LEVEL
  assert.equal(reply[4], 0x00); // status OK
  assert.equal(reply.readUInt16LE(5), 8450);

  // Query Control/Status characteristic
  await bridge.dispatch({
    id: 4,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_CTRL_UUID,
      message: Buffer.from([0x01]).toString('base64'),
    },
  });
  const ctrlChunks = bridge.drainNotifications(BW_GATT.CHAR_CTRL_UUID);
  assert.equal(ctrlChunks.length, 1);
  const status = parseStatusPacket(ctrlChunks[0]);
  assert.equal(status.version, 1);
  assert.equal(status.mode, 2); // BW_MODE_NXT
  assert.equal(status.linkState, 3); // CONNECTED
  assert.equal(status.attMtu, 247);
  assert.equal(status.txFrames, 1);
  assert.equal(status.rxFrames, 1);
  assert.equal(status.errCount, 0);
});

test('RCX 38 kHz IR over BLE GATT suppresses half-duplex TX echo and forwards brick reply', async (t) => {
  const hub = new SimulatedRcxHub({ batteryMv: 8200, injectEcho: true });
  const bridge = new VirtualEsp32Bridge({ mode: 'rcx', mtu: 23, hub });
  await bridge.start();
  t.after(() => bridge.stop());

  await bridge.dispatch({
    id: 1,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
  });

  // 1. Send RCX ALIVE (0x10)
  const aliveWire = SimulatedRcxHub.encodeRcx([0x10]);
  await bridge.dispatch({
    id: 2,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: aliveWire.toString('base64'),
    },
  });

  const aliveReply = Buffer.concat(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.deepEqual(aliveReply, SimulatedRcxHub.encodeRcx([0xef]));

  // 2. Send RCX GET_BATTERY_POWER (0x38 with toggle bit set)
  const battWire = SimulatedRcxHub.encodeRcx([0x38]);
  await bridge.dispatch({
    id: 3,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: battWire.toString('base64'),
    },
  });

  const battReply = Buffer.concat(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID));
  const expectedReply = SimulatedRcxHub.encodeRcx([0xc7, 8200 & 0xff, (8200 >> 8) & 0xff]);
  assert.deepEqual(battReply, expectedReply);
});

test('Dual 38 kHz IR bridge multiplexes Power Functions (PF) and RCX on one ESP32', async (t) => {
  const pf = new SimulatedPfReceiver();
  const rcx = new SimulatedRcxHub({ batteryMv: 8100, injectEcho: true });
  const dualHub = {
    onBytes(frame) {
      if (frame[0] === 0xa5) return pf.onBytes(frame);
      return rcx.onBytes(frame);
    },
  };
  const bridge = new VirtualEsp32Bridge({ mode: 'ir_dual', mtu: 23, hub: dualHub });
  await bridge.start();
  t.after(() => bridge.stop());

  await bridge.dispatch({
    id: 1,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
  });

  // 1. Send PF Combo PWM (Ch 2, Red=FWD_7, Blue=REV_4) -> [0xA5, 5, hi, lo]
  const word = SimulatedPfReceiver.packComboPwm(1, 0x07, 0x0c);
  const pfFrame = Buffer.from([0xa5, 5, (word >> 8) & 0xff, word & 0xff]);
  await bridge.dispatch({
    id: 2,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: pfFrame.toString('base64'),
    },
  });
  assert.equal(pf.commands.length, 1);
  assert.equal(pf.commands[0].word, word);
  assert.equal(pf.commands[0].channel, 1);
  assert.equal(pf.commands[0].repeats, 5);

  // 2. Immediately follow with an RCX ALIVE frame on the same 38 kHz IR ESP32
  const aliveWire = SimulatedRcxHub.encodeRcx([0x10]);
  await bridge.dispatch({
    id: 3,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: aliveWire.toString('base64'),
    },
  });
  const reply = Buffer.concat(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.deepEqual(reply, SimulatedRcxHub.encodeRcx([0xef]));
});

test('2.4 GHz bridges handle Mould King BLE-Adv and nRF24L01+/XN297 air packets', async (t) => {
  // 1. Mould King 4.0 BLE-Advertising (0xFFF0) — zero extra hardware on ESP32
  const air = new SimulatedRf24Air();
  const mkBridge = new VirtualEsp32Bridge({ mode: 'rf24_ble_adv', mtu: 247, hub: air });
  await mkBridge.start();
  t.after(() => mkBridge.stop());

  // [0xB5, sub=0x02 (MK4 channels), len=4, +7, -5, 0, +3]
  const mk4Cmd = Buffer.from([0xb5, 0x02, 0x04, 7, 251, 0, 3]);
  await mkBridge.dispatch({
    id: 1,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: mk4Cmd.toString('base64'),
    },
  });
  assert.equal(air.advFrames.length, 1);
  assert.equal(air.advFrames[0].sub, 0x02);
  assert.deepEqual(air.advFrames[0].payload, Buffer.from([7, 251, 0, 3]));

  // 2. Proprietary 2.4 GHz GFSK (nRF24L01+ / XN297) on bw-board `nrf24:76` air space
  const nrfBridge = new VirtualEsp32Bridge({ mode: 'rf24_nrf24', mtu: 247, hub: air });
  await nrfBridge.start();
  t.after(() => nrfBridge.stop());

  // [0xB5, sub=0x20 (XN297 TX), len=10, rf_ch=76, addr(5B), payload(4B)]
  const xnCmd = Buffer.from([0xb5, 0x20, 10, 76, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xde, 0xad, 0xbe, 0xef]);
  await nrfBridge.dispatch({
    id: 2,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: xnCmd.toString('base64'),
    },
  });
  const pkts = air.nrf24Spaces.get('nrf24:76');
  assert.equal(pkts.length, 1);
  assert.deepEqual(pkts[0].addr, Buffer.from([0xc1, 0xc2, 0xc3, 0xc4, 0xc5]));
  assert.deepEqual(pkts[0].payload, Buffer.from([0xde, 0xad, 0xbe, 0xef]));
});

// ============================================================================
// Independent JS reference helpers for Mould King BLE-Ch37 / RF whitening & CRC
// ============================================================================

function bitrev8(b) {
  let x = b & 0xff;
  x = ((x & 0xf0) >> 4) | ((x & 0x0f) << 4);
  x = ((x & 0xcc) >> 2) | ((x & 0x33) << 2);
  x = ((x & 0xaa) >> 1) | ((x & 0x55) << 1);
  return x & 0xff;
}

function crc16CcittFalse(bytes, init = 0xffff) {
  let crc = init & 0xffff;
  for (const b of bytes) {
    crc ^= (b & 0xff) << 8;
    for (let bit = 0; bit < 8; bit++) {
      if (crc & 0x8000) {
        crc = ((crc << 1) ^ 0x1021) & 0xffff;
      } else {
        crc = (crc << 1) & 0xffff;
      }
    }
  }
  return crc;
}

function lfsrWhiten(buf, seed, skipBytes = 0) {
  const out = Buffer.from(buf);
  let lfsr = seed & 0x7f;
  for (let i = 0; i < skipBytes + out.length; i++) {
    let mask = 0;
    for (let bit = 0; bit < 8; bit++) {
      const outBit = (lfsr >> 6) & 1;
      mask |= outBit << (7 - bit);
      lfsr = (lfsr << 1) & 0x7f;
      if (outBit) lfsr ^= 0x11;
    }
    if (i >= skipBytes) {
      out[i - skipBytes] ^= mask;
    }
  }
  return out;
}

function decodeMkBleAdv(advBuf, telegramLen) {
  assert.equal(advBuf.length, 28);
  assert.equal(advBuf[0], 27); // AD length
  assert.equal(advBuf[1], 0xff); // Manufacturer Specific Data
  assert.equal(advBuf.readUInt16LE(2), 0xfff0); // Mould King company ID

  // Invert BLE Ch37 de-whitening (seed 0x25, skip 15)
  const step1 = lfsrWhiten(advBuf.subarray(4), 0x25, 15);
  assert.equal(step1[0], 0xaa);
  assert.equal(step1[1], 0x55);

  // Invert RF whitening (seed 0x3F) over 5B addr + telegramLen + 2B CRC
  const rfSlice = lfsrWhiten(step1.subarray(2, 2 + 5 + telegramLen + 2), 0x3f, 0);
  const crcInput = rfSlice.subarray(0, 5 + telegramLen);
  const expectedCrc = crc16CcittFalse(crcInput, 0xffff);
  const gotCrc = rfSlice.readUInt16BE(5 + telegramLen);
  assert.equal(gotCrc, expectedCrc, 'Mould King inner RF CRC-16 mismatch');

  const addr = Buffer.alloc(5);
  for (let i = 0; i < 5; i++) {
    addr[4 - i] = bitrev8(rfSlice[i]);
  }
  const telegram = Buffer.alloc(telegramLen);
  for (let i = 0; i < telegramLen; i++) {
    telegram[i] = bitrev8(rfSlice[5 + i]);
  }
  return { addr, telegram };
}

// ============================================================================
// Expanded Multi-Hub, Fault-Injection & Two-Way Air-Space Simulation Tests
// ============================================================================

test('Multi-hub concurrent bridge simulation drives EV3 + NXT + RCX + PF + MK + nRF24 simultaneously', async (t) => {
  const ev3Hub = new SimulatedEv3Hub();
  const nxtHub = new SimulatedNxtHub({ batteryMv: 8320 });
  const rcxHub = new SimulatedRcxHub({ batteryMv: 7950, injectEcho: true });
  const pfRx = new SimulatedPfReceiver();
  const mkAir = new SimulatedRf24Air();
  const nrfAir = new SimulatedRf24Air();
  const nrfReceiver = new SimulatedNrf24Receiver({
    rfChannel: 76,
    address: Buffer.from([0xc1, 0xc2, 0xc3, 0xc4, 0xc5]),
    onPacket: (p) => Buffer.from([0x55, p[0] ^ 0xff]),
  });
  nrfAir.attachReceiver(nrfReceiver);

  const bridges = {
    ev3: new VirtualEsp32Bridge({ mode: 'ev3', mtu: 23, hub: ev3Hub }),
    nxt: new VirtualEsp32Bridge({ mode: 'nxt', mtu: 247, hub: nxtHub }),
    rcx: new VirtualEsp32Bridge({ mode: 'rcx', mtu: 23, hub: rcxHub }),
    pf: new VirtualEsp32Bridge({ mode: 'pf', mtu: 23, hub: pfRx }),
    mk: new VirtualEsp32Bridge({ mode: 'rf24_ble_adv', mtu: 247, hub: mkAir }),
    nrf: new VirtualEsp32Bridge({ mode: 'rf24_nrf24', mtu: 23, hub: nrfAir }),
  };

  await Promise.all(Object.values(bridges).map((b) => b.start()));
  t.after(() => Promise.all(Object.values(bridges).map((b) => b.stop())));

  await Promise.all(
    Object.values(bridges).map((b) =>
      b.dispatch({
        id: 1,
        method: 'startNotifications',
        params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
      }),
    ),
  );

  // Build frames for all 6 bridges
  const ev3Payload = Buffer.alloc(24);
  ev3Payload[0] = 0x11;
  ev3Payload[1] = 0x00;
  ev3Payload[2] = 0x00; // DIRECT_COMMAND_REPLY
  const ev3Frame = Buffer.concat([Buffer.from([24, 0]), ev3Payload]);
  const nxtReq = Buffer.from([0x02, 0x00, 0x00, 0x0b]); // GET_BATTERY_LEVEL
  const rcxReq = SimulatedRcxHub.encodeRcx([0x30]); // GET_BATTERY_POWER
  const pfWord = SimulatedPfReceiver.packComboPwm(2, 0x06, 0x0a);
  const pfFrame = Buffer.from([0xa5, 5, (pfWord >> 8) & 0xff, pfWord & 0xff]);
  const mkFrame = Buffer.from([0xb5, 0x04, 0x07, 1, 7, -7, 3, -3, 0, 5]); // MK6 mod 1
  const nrfFrame = Buffer.from([0xb5, 0x20, 8, 76, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xaa, 0xbb]);

  const send = (bridge, buf) =>
    bridge.dispatch({
      id: 2,
      method: 'write',
      params: {
        serviceId: BW_GATT.SERVICE_UUID,
        characteristicId: BW_GATT.CHAR_RX_UUID,
        message: buf.toString('base64'),
      },
    });

  // Fire all 6 bridges concurrently
  await Promise.all([
    send(bridges.ev3, ev3Frame),
    send(bridges.nxt, nxtReq),
    send(bridges.rcx, rcxReq),
    send(bridges.pf, pfFrame),
    send(bridges.mk, mkFrame),
    send(bridges.nrf, nrfFrame),
  ]);

  // Verify every hub received & replied cleanly with zero cross-talk
  const ev3Reply = Buffer.concat(bridges.ev3.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.equal(ev3Reply.readUInt16LE(0), 25);
  assert.equal(ev3Reply[2], 0x11);

  const nxtReply = Buffer.concat(bridges.nxt.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.equal(nxtReply.readUInt16LE(5), 8320);

  const rcxReply = Buffer.concat(bridges.rcx.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.deepEqual(rcxReply, SimulatedRcxHub.encodeRcx([0xcf, 7950 & 0xff, (7950 >> 8) & 0xff]));

  assert.equal(pfRx.commands.length, 1);
  assert.equal(pfRx.commands[0].word, pfWord);

  assert.equal(mkAir.advFrames.length, 1);
  assert.equal(mkAir.advFrames[0].sub, 0x04);

  const nrfReply = Buffer.concat(bridges.nrf.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.equal(nrfReply[0], 0xb5);
  assert.equal(nrfReply[1], 0x21); // BW_RF24_CMD_XN297_RX
  assert.deepEqual(nrfReply.subarray(3 + 1 + 5), Buffer.from([0x55, 0xaa ^ 0xff]));
});

test('Stress: minimum ATT MTU (20-byte) multi-packet fragmentation burst & reassembly', async (t) => {
  const hub = new SimulatedEv3Hub();
  const bridge = new VirtualEsp32Bridge({ mode: 'ev3', mtu: 23, hub });
  await bridge.start();
  t.after(() => bridge.stop());

  await bridge.dispatch({
    id: 1,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
  });
  await bridge.dispatch({
    id: 2,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_CTRL_UUID },
  });

  const BURST_COUNT = 20;
  const sentFrames = [];
  for (let seq = 0; seq < BURST_COUNT; seq++) {
    // 105-byte EV3 frame -> requires 6 BLE chunks (20+20+20+20+20+5) at ATT MTU 23
    const payloadLen = 103;
    const frame = Buffer.alloc(2 + payloadLen);
    frame.writeUInt16LE(payloadLen, 0);
    frame[2] = seq & 0xff;
    frame[3] = (seq >> 8) & 0xff;
    frame[4] = 0x00; // DIRECT_COMMAND_REPLY
    for (let i = 5; i < frame.length; i++) {
      frame[i] = (seq * 17 + i) & 0xff;
    }
    sentFrames.push(frame);
    await bridge.dispatch({
      id: 10 + seq,
      method: 'write',
      params: {
        serviceId: BW_GATT.SERVICE_UUID,
        characteristicId: BW_GATT.CHAR_RX_UUID,
        message: frame.toString('base64'),
      },
    });
  }

  // Every TX frame must arrive at the hub bit-exact
  assert.equal(hub.received.length, BURST_COUNT);
  for (let seq = 0; seq < BURST_COUNT; seq++) {
    assert.deepEqual(hub.received[seq], sentFrames[seq]);
  }

  // Every BLE TX notification chunk must respect the 20-byte ATT payload cap
  const txChunks = bridge.drainNotifications(BW_GATT.CHAR_TX_UUID);
  assert.equal(txChunks.length, BURST_COUNT * 2); // each 27-byte reply -> 20 + 7
  for (const c of txChunks) {
    assert.ok(c.length <= 20, `chunk exceeded 20-byte MTU payload: ${c.length}`);
  }
  const stream = Buffer.concat(txChunks);
  for (let seq = 0; seq < BURST_COUNT; seq++) {
    const slice = stream.subarray(seq * 27, (seq + 1) * 27);
    assert.equal(slice.readUInt16LE(0), 25);
    assert.equal(slice[2], seq & 0xff);
    assert.equal(slice[4], 0x02);
  }

  // Verify zero framing errors in C11 status packet
  await bridge.dispatch({
    id: 99,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_CTRL_UUID,
      message: Buffer.from([0x01]).toString('base64'),
    },
  });
  const status = parseStatusPacket(bridge.drainNotifications(BW_GATT.CHAR_CTRL_UUID)[0]);
  assert.equal(status.txFrames, BURST_COUNT);
  assert.equal(status.rxFrames, BURST_COUNT);
  assert.equal(status.errCount, 0);
});

test('Fault-injection: half-duplex RCX 38 kHz IR local TX echo + line noise corruption + clean resync', async (t) => {
  // Inject ambient IR noise before and after replies alongside the local TX echo
  const hub = new SimulatedRcxHub({
    batteryMv: 8080,
    injectEcho: true,
    noisePrefix: Buffer.from([0x13, 0x37, 0x55, 0x00]), // false 0x55 start + garbage
    noiseSuffix: Buffer.from([0xfe, 0xab]),
  });
  const bridge = new VirtualEsp32Bridge({ mode: 'rcx', mtu: 23, hub });
  await bridge.start();
  t.after(() => bridge.stop());

  await bridge.dispatch({
    id: 1,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
  });
  await bridge.dispatch({
    id: 2,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_CTRL_UUID },
  });

  // 1. Inject a corrupted RCX frame (bad complement byte) directly from the IR line
  const corruptWire = Buffer.from([0x55, 0xff, 0x00, 0xef, 0x00, 0xef, 0x10]);
  await bridge.injectHubRx(corruptWire, { flushRcx: true });
  assert.equal(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID).length, 0);

  // 2. Now send a valid ALIVE command; echo + noise prefix must be stripped and reply delivered cleanly
  const aliveWire = SimulatedRcxHub.encodeRcx([0x10]);
  // Clear noiseSuffix for exact idle-gap boundary on valid reply, keep echo + noisePrefix
  hub.noiseSuffix = null;
  await bridge.dispatch({
    id: 3,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: aliveWire.toString('base64'),
    },
  });
  const aliveReply = Buffer.concat(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.deepEqual(aliveReply, SimulatedRcxHub.encodeRcx([0xef]));

  // 3. Follow immediately with GET_BATTERY_POWER to verify clean resync
  const battWire = SimulatedRcxHub.encodeRcx([0x38]);
  await bridge.dispatch({
    id: 4,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: battWire.toString('base64'),
    },
  });
  const battReply = Buffer.concat(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.deepEqual(battReply, SimulatedRcxHub.encodeRcx([0xc7, 8080 & 0xff, (8080 >> 8) & 0xff]));

  // 4. Status must record the 1 corrupted frame error and 2 clean RX replies
  await bridge.dispatch({
    id: 5,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_CTRL_UUID,
      message: Buffer.from([0x01]).toString('base64'),
    },
  });
  const status = parseStatusPacket(bridge.drainNotifications(BW_GATT.CHAR_CTRL_UUID)[0]);
  assert.equal(status.txFrames, 2);
  assert.equal(status.rxFrames, 2);
  assert.ok(status.errCount >= 1, 'corrupted IR frame should increment errCount');
});

test('Power Functions: 5-frame anti-collision timing & LRC verification across all 4 channels and modes', async (t) => {
  const pf = new SimulatedPfReceiver();
  const bridge = new VirtualEsp32Bridge({ mode: 'pf', mtu: 23, hub: pf });
  await bridge.start();
  t.after(() => bridge.stop());

  // 1. Verify LEGO PF RC v1.20 5-frame channel anti-collision repeat delays for all 4 channels
  const expectedDelays = [
    [64, 80, 80, 96, 96],   // Ch 1 (0): (4-0)*16, 80, 80, (6+0)*16, (6+0)*16
    [48, 80, 80, 128, 128], // Ch 2 (1): (4-1)*16, 80, 80, (6+2)*16, (6+2)*16
    [32, 80, 80, 160, 160], // Ch 3 (2): (4-2)*16, 80, 80, (6+4)*16, (6+4)*16
    [16, 80, 80, 192, 192], // Ch 4 (3): (4-3)*16, 80, 80, (6+6)*16, (6+6)*16
  ];
  for (let ch = 0; ch < 4; ch++) {
    const delays = await bridge.queryPfTiming(ch);
    assert.deepEqual(delays, expectedDelays[ch], `PF anti-collision delays mismatch for ch ${ch}`);
  }

  // 2. Verify all 5 PF modes across all 4 channels (20 valid frames) + 18-pulse RMT round-trip
  let sentCount = 0;
  for (let ch = 0; ch < 4; ch++) {
    const words = [
      SimulatedPfReceiver.packComboDirect(ch, (ch & 1) === 1, 0x01, 0x02),
      SimulatedPfReceiver.packSinglePwm(ch, false, 0, 0x07),
      SimulatedPfReceiver.packSingleCst(ch, true, 1, 0x04),
      SimulatedPfReceiver.packComboPwm(ch, 0x05, 0x0b),
      SimulatedPfReceiver.packExtended(ch, false, 0x02),
    ];
    for (const word of words) {
      // C11 38 kHz RMT 18-pulse encode -> decode round-trip
      const rt = await bridge.roundTripPfPulses(word);
      assert.equal(rt.ret, 0);
      assert.equal(rt.pulseCount, 18);
      assert.equal(rt.pfWord, word);

      const frame = Buffer.from([0xa5, 5, (word >> 8) & 0xff, word & 0xff]);
      await bridge.dispatch({
        id: 10 + sentCount,
        method: 'write',
        params: {
          serviceId: BW_GATT.SERVICE_UUID,
          characteristicId: BW_GATT.CHAR_RX_UUID,
          message: frame.toString('base64'),
        },
      });
      sentCount++;
    }
  }
  assert.equal(pf.commands.length, 20);

  // 3. Fault-injection: corrupt LRC nibble -> C11 PF parser must reject and not forward to IR
  const badWord = SimulatedPfReceiver.packComboPwm(0, 0x07, 0x07) ^ 0x0001;
  const badFrame = Buffer.from([0xa5, 5, (badWord >> 8) & 0xff, badWord & 0xff]);
  await bridge.dispatch({
    id: 99,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: badFrame.toString('base64'),
    },
  });
  assert.equal(pf.commands.length, 20, 'corrupted LRC frame must be rejected');
});

test('Mould King 4.0 & 6.0 multi-channel motor ramp whitening, CRC-16 & BLE-ch37 AD verification', async (t) => {
  const air = new SimulatedRf24Air();
  const bridge = new VirtualEsp32Bridge({ mode: 'rf24_ble_adv', mtu: 247, hub: air });
  await bridge.start();
  t.after(() => bridge.stop());

  const expectedAddr = Buffer.from([0xc1, 0xc2, 0xc3, 0xc4, 0xc5]);

  // 1. Mould King 4.0 full ramp -7..+7 across all 4 channels
  for (let s = -7; s <= 7; s++) {
    const speeds = [s, -s, Math.max(-7, Math.min(7, s + 1)), Math.max(-7, Math.min(7, -s - 1))];
    const adv = await bridge.buildMk4Adv(speeds);
    const { addr, telegram } = decodeMkBleAdv(adv, 8);
    assert.deepEqual(addr, expectedAddr);
    assert.equal(telegram[0], 0x7d);
    assert.equal(telegram[1], 0x7b);
    assert.equal(telegram[2], 0xa7);
    const expectedNib = (v) => (v === 0 ? 0x08 : v > 0 ? 0x08 + v : 0x08 - -v);
    assert.equal((telegram[3] >> 4) & 0x0f, expectedNib(speeds[0]));
    assert.equal(telegram[3] & 0x0f, expectedNib(speeds[1]));
    assert.equal((telegram[4] >> 4) & 0x0f, expectedNib(speeds[2]));
    assert.equal(telegram[4] & 0x0f, expectedNib(speeds[3]));
  }

  // 2. Mould King 6.0 full ramp across modules 0..2 and all 6 channels
  const modHeaders = [0x61, 0x62, 0x63];
  for (let mod = 0; mod < 3; mod++) {
    for (const s of [-7, -4, 0, 4, 7]) {
      const speeds = [s, -s, Math.trunc(s / 2), -Math.trunc(s / 2), s, 0];
      const adv = await bridge.buildMk6Adv(mod, speeds);
      const { addr, telegram } = decodeMkBleAdv(adv, 10);
      assert.deepEqual(addr, expectedAddr);
      assert.equal(telegram[0], modHeaders[mod]);
      assert.equal(telegram[1], 0x7b);
      assert.equal(telegram[2], 0xa7);
      for (let i = 0; i < 6; i++) {
        assert.equal(telegram[3 + i], (0x80 + speeds[i] * 16) & 0xff);
      }
    }
  }
});

test('Two-way bw-board nrf24:${RF_CH} air-space simulation: TX->RX, channel isolation, NOACK & XN297', async (t) => {
  const air = new SimulatedRf24Air();
  const addr76 = Buffer.from([0xc1, 0xc2, 0xc3, 0xc4, 0xc5]);
  const addr40 = Buffer.from([0xd1, 0xd2, 0xd3, 0xd4, 0xd5]);

  const rxCh76 = new SimulatedNrf24Receiver({
    rfChannel: 76,
    address: addr76,
    onPacket: (payload) => Buffer.concat([Buffer.from([0xee]), payload]),
  });
  const rxCh40 = new SimulatedNrf24Receiver({
    rfChannel: 40,
    address: addr40,
    onPacket: (payload) => Buffer.concat([Buffer.from([0x40]), payload]),
  });
  air.attachReceiver(rxCh76);
  air.attachReceiver(rxCh40);

  const bridge = new VirtualEsp32Bridge({ mode: 'rf24_nrf24', mtu: 23, hub: air });
  await bridge.start();
  t.after(() => bridge.stop());

  await bridge.dispatch({
    id: 1,
    method: 'startNotifications',
    params: { serviceId: BW_GATT.SERVICE_UUID, characteristicId: BW_GATT.CHAR_TX_UUID },
  });

  // 1. Two-way TX -> RX on `nrf24:76` (with ACK reply chunked back over 20-byte BLE MTU)
  const payload76 = Buffer.from([0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c]);
  const txCmd76 = Buffer.concat([Buffer.from([0xb5, 0x20, 1 + 5 + payload76.length, 76]), addr76, payload76]);
  await bridge.dispatch({
    id: 2,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: txCmd76.toString('base64'),
    },
  });

  assert.equal(rxCh76.received.length, 1);
  assert.equal(rxCh40.received.length, 0, 'nrf24:76 transmission must not leak to nrf24:40');
  const replyChunks = bridge.drainNotifications(BW_GATT.CHAR_TX_UUID);
  assert.ok(replyChunks.length >= 2, '22-byte reply should fragment across 20-byte MTU chunks');
  const reply76 = Buffer.concat(replyChunks);
  assert.equal(reply76[0], 0xb5);
  assert.equal(reply76[1], 0x21); // BW_RF24_CMD_XN297_RX
  assert.equal(reply76[3], 76);
  assert.deepEqual(reply76.subarray(4, 9), addr76);
  assert.deepEqual(reply76.subarray(9), Buffer.concat([Buffer.from([0xee]), payload76]));

  // 2. Channel isolation: transmit on `nrf24:40` -> only rxCh40 receives & replies
  const payload40 = Buffer.from([0xca, 0xfe]);
  const txCmd40 = Buffer.concat([Buffer.from([0xb5, 0x20, 1 + 5 + payload40.length, 40]), addr40, payload40]);
  await bridge.dispatch({
    id: 3,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: txCmd40.toString('base64'),
    },
  });
  assert.equal(rxCh76.received.length, 1, 'nrf24:40 transmission must not leak to nrf24:76');
  assert.equal(rxCh40.received.length, 1);
  const reply40 = Buffer.concat(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID));
  assert.equal(reply40[3], 40);
  assert.deepEqual(reply40.subarray(9), Buffer.from([0x40, 0xca, 0xfe]));

  // 3. NOACK (0x22): receiver gets payload, but suppresses ACK so zero BLE notifications arrive
  const noAckCmd = Buffer.concat([
    Buffer.from([0xb5, 0x22, 1 + 5 + 3, 76]),
    addr76,
    Buffer.from([0x99, 0x88, 0x77]),
  ]);
  await bridge.dispatch({
    id: 4,
    method: 'write',
    params: {
      serviceId: BW_GATT.SERVICE_UUID,
      characteristicId: BW_GATT.CHAR_RX_UUID,
      message: noAckCmd.toString('base64'),
    },
  });
  assert.equal(rxCh76.received.length, 2);
  assert.equal(rxCh76.received[1].noAck, true);
  assert.equal(bridge.drainNotifications(BW_GATT.CHAR_TX_UUID).length, 0);

  // 4. XN297 over-the-air framing via C11 firmware codec + 1-bit corruption rejection
  const xnPayload = Buffer.from([0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc]);
  const xnPkt = await bridge.encodeXn297(addr76, xnPayload);
  assert.equal(xnPkt.length, 5 + xnPayload.length + 2);

  const decoded = await bridge.decodeXn297(xnPkt);
  assert.equal(decoded.ret, 0);
  assert.deepEqual(decoded.xnAddr, addr76);
  assert.deepEqual(decoded.xnPayload, xnPayload);

  // Flip 1 bit in whitened air packet -> must fail CRC-16 (-4 == BW_ERR_CHECKSUM)
  const corrupted = Buffer.from(xnPkt);
  corrupted[7] ^= 0x10;
  const badDec = await bridge.decodeXn297(corrupted);
  assert.equal(badDec.ret, -4, '1-bit corrupted XN297 packet must fail CRC check');
});
