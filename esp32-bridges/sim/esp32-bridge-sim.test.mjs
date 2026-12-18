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
