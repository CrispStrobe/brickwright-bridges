/**
 * virtual-esp32-bridge.mjs — Brickwright ScratchLink BLE simulator backed by
 * the compiled C11 ESP32 bridge core (`build/bw_bridge_sim_cli`).
 *
 * Implements the same ScratchLink JSON-RPC 2.0 BLE surface as Brickwright's
 * `apps/tauri/src-tauri/src/scratchlink/ble.rs` (`discover`, `connect`,
 * `getServices`, `startNotifications`, `write`, `characteristicDidChange`),
 * so EV3, NXT, and RCX bridges can be verified end-to-end without hardware.
 */
import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
export const DEFAULT_SIM_CLI = join(__dirname, '..', 'build', 'bw_bridge_sim_cli');

export const BW_GATT = Object.freeze({
  SERVICE_UUID: '6e400001-b5a3-f393-e0a9-e50e24dcca9e',
  CHAR_RX_UUID: '6e400002-b5a3-f393-e0a9-e50e24dcca9e',
  CHAR_TX_UUID: '6e400003-b5a3-f393-e0a9-e50e24dcca9e',
  CHAR_CTRL_UUID: '6e400004-b5a3-f393-e0a9-e50e24dcca9e',
});

export function parseStatusPacket(bytes) {
  if (bytes.length < 12) {
    throw new Error(`Expected 12-byte status packet, got ${bytes.length}`);
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  return {
    version: bytes[0],
    mode: bytes[1],
    linkState: bytes[2],
    rssi: view.getInt8(3),
    attMtu: view.getUint16(4, true),
    txFrames: view.getUint16(6, true),
    rxFrames: view.getUint16(8, true),
    errCount: view.getUint16(10, true),
  };
}

/**
 * Virtual EV3 hub responding to length-prefixed EV3 direct commands.
 */
export class SimulatedEv3Hub {
  constructor() {
    this.received = [];
  }

  onBytes(frame) {
    this.received.push(Buffer.from(frame));
    const payloadLen = frame.readUInt16LE(0);
    if (frame.length !== payloadLen + 2) return null;
    const cntLo = frame[2];
    const cntHi = frame[3];
    const cmdType = frame[4];
    if (cmdType === 0x00) {
      // Direct command with reply -> echo counter + 22 bytes of simulated sensor data
      const replyPayload = Buffer.alloc(25);
      replyPayload[0] = cntLo;
      replyPayload[1] = cntHi;
      replyPayload[2] = 0x02; // DIRECT_REPLY_OK
      for (let i = 3; i < replyPayload.length; i++) {
        replyPayload[i] = (0x40 + i) & 0xff;
      }
      const out = Buffer.alloc(2 + replyPayload.length);
      out.writeUInt16LE(replyPayload.length, 0);
      replyPayload.copy(out, 2);
      return out;
    }
    return null;
  }
}

/**
 * Virtual NXT hub responding to length-prefixed SPP telegrams.
 */
export class SimulatedNxtHub {
  constructor({ batteryMv = 8450 } = {}) {
    this.batteryMv = batteryMv;
    this.received = [];
    this.keepalives = 0;
  }

  onBytes(frame) {
    this.received.push(Buffer.from(frame));
    const cmdType = frame[2];
    const opcode = frame[3];
    if (opcode === 0x0d) {
      this.keepalives++;
      return null;
    }
    if (cmdType === 0x00 && opcode === 0x0b) {
      // GET_BATTERY_LEVEL -> [len=5, 0, 0x02, 0x0B, status=0x00, mv_lo, mv_hi]
      const out = Buffer.alloc(7);
      out.writeUInt16LE(5, 0);
      out[2] = 0x02;
      out[3] = 0x0b;
      out[4] = 0x00;
      out.writeUInt16LE(this.batteryMv, 5);
      return out;
    }
    return null;
  }
}

/**
 * Virtual RCX hub over a half-duplex 38 kHz IR channel.
 * Returns BOTH the local IR echo of the transmitted frame AND the RCX reply,
 * exercising the ESP32 bridge's echo suppression end-to-end.
 */
export class SimulatedRcxHub {
  constructor({ batteryMv = 8200, injectEcho = true, noisePrefix = null, noiseSuffix = null } = {}) {
    this.batteryMv = batteryMv;
    this.injectEcho = injectEcho;
    this.noisePrefix = noisePrefix ? Buffer.from(noisePrefix) : null;
    this.noiseSuffix = noiseSuffix ? Buffer.from(noiseSuffix) : null;
    this.received = [];
  }

  static encodeRcx(payload) {
    const out = Buffer.alloc(3 + 2 * (payload.length + 1));
    out[0] = 0x55;
    out[1] = 0xff;
    out[2] = 0x00;
    let sum = 0;
    let pos = 3;
    for (const b of payload) {
      sum = (sum + b) & 0xff;
      out[pos++] = b;
      out[pos++] = (~b) & 0xff;
    }
    out[pos++] = sum;
    out[pos++] = (~sum) & 0xff;
    return out;
  }

  onBytes(wire) {
    this.received.push(Buffer.from(wire));
    if (wire.length < 7 || wire[0] !== 0x55 || wire[1] !== 0xff || wire[2] !== 0x00) {
      return null;
    }
    const op = wire[3] & ~0x08;
    const replyOp = (~wire[3]) & 0xff;
    let replyWire = null;
    if (op === 0x10) {
      // ALIVE -> complement of opcode
      replyWire = SimulatedRcxHub.encodeRcx([replyOp]);
    } else if (op === 0x30) {
      // GET_BATTERY_POWER -> complement + uint16le mV
      replyWire = SimulatedRcxHub.encodeRcx([
        replyOp,
        this.batteryMv & 0xff,
        (this.batteryMv >> 8) & 0xff,
      ]);
    }
    const parts = [];
    if (this.injectEcho) parts.push(Buffer.from(wire));
    if (this.noisePrefix && this.noisePrefix.length > 0) parts.push(this.noisePrefix);
    if (replyWire) parts.push(replyWire);
    if (this.noiseSuffix && this.noiseSuffix.length > 0) parts.push(this.noiseSuffix);
    return parts.length > 0 ? Buffer.concat(parts) : null;
  }
}

/**
 * Virtual Power Functions (LEGO PF RC v1.20 / CaDA / Mould King PF-IR) receiver.
 */
export class SimulatedPfReceiver {
  constructor() {
    this.commands = [];
  }

  static packComboPwm(channel, pwmA, pwmB, address = false) {
    const n1 = (address ? 0x08 : 0x00) | 0x04 | (channel & 0x03);
    const n2 = pwmB & 0x0f;
    const n3 = pwmA & 0x0f;
    const lrc = (0x0f ^ n1 ^ n2 ^ n3) & 0x0f;
    return (n1 << 12) | (n2 << 8) | (n3 << 4) | lrc;
  }

  static packEscape0(channel, toggle, mode, data, address = false) {
    const n1 = (toggle ? 0x08 : 0x00) | (channel & 0x03);
    const n2 = (address ? 0x08 : 0x00) | (mode & 0x07);
    const n3 = data & 0x0f;
    const lrc = (0x0f ^ n1 ^ n2 ^ n3) & 0x0f;
    return (n1 << 12) | (n2 << 8) | (n3 << 4) | lrc;
  }

  static packComboDirect(channel, toggle, outA, outB) {
    return SimulatedPfReceiver.packEscape0(channel, toggle, 0x01, ((outB & 0x03) << 2) | (outA & 0x03));
  }

  static packSinglePwm(channel, toggle, output, pwm) {
    return SimulatedPfReceiver.packEscape0(channel, toggle, output ? 0x05 : 0x04, pwm & 0x0f);
  }

  static packSingleCst(channel, toggle, output, cstCmd) {
    return SimulatedPfReceiver.packEscape0(channel, toggle, output ? 0x07 : 0x06, cstCmd & 0x0f);
  }

  static packExtended(channel, toggle, extCmd) {
    return SimulatedPfReceiver.packEscape0(channel, toggle, 0x00, extCmd & 0x0f);
  }

  onBytes(frame) {
    if (frame.length === 4 && frame[0] === 0xa5) {
      const repeats = frame[1];
      const word = frame.readUInt16BE(2);
      const n1 = (word >> 12) & 0x0f;
      const n2 = (word >> 8) & 0x0f;
      const n3 = (word >> 4) & 0x0f;
      const lrc = word & 0x0f;
      if (((0x0f ^ n1 ^ n2 ^ n3) & 0x0f) !== lrc) return null;
      this.commands.push({ repeats, word, channel: n1 & 0x03, escape: Boolean(n1 & 0x04), n2, n3 });
    }
    return null;
  }
}

/**
 * Simulated nRF24L01+ / XN297 receiver attached to a `bw-board` `nrf24:${rfCh}`
 * air space. Supports channel isolation, address matching, NOACK suppression,
 * and two-way reply envelopes (`[0xB5, 0x21, len, ch, addr(5B), reply...]`).
 */
export class SimulatedNrf24Receiver {
  constructor({ rfChannel, address, onPacket = null } = {}) {
    this.rfChannel = rfChannel & 0x7f;
    this.address = Buffer.from(address);
    this.onPacket = onPacket;
    this.received = [];
  }

  receive({ rfCh, addr, payload, noAck }) {
    if ((rfCh & 0x7f) !== this.rfChannel) return null;
    if (!this.address.equals(addr)) return null;
    this.received.push({ rfCh, addr: Buffer.from(addr), payload: Buffer.from(payload), noAck });
    if (noAck) return null;
    const replyPayload = this.onPacket
      ? this.onPacket(payload, { rfCh, addr })
      : Buffer.concat([Buffer.from([0xac]), payload]);
    if (!replyPayload || replyPayload.length === 0) return null;
    const body = Buffer.concat([Buffer.from([this.rfChannel]), this.address, replyPayload]);
    return Buffer.concat([Buffer.from([0xb5, 0x21, body.length]), body]);
  }
}

/**
 * Virtual 2.4 GHz RF air receiver supporting both Mould King BLE-Adv (0xFFF0)
 * and two-way nRF24L01+ / XN297 packets keyed by `nrf24:${rfCh}` (matching bw-board).
 */
export class SimulatedRf24Air {
  constructor() {
    this.advFrames = [];
    this.nrf24Spaces = new Map(); // `nrf24:${ch}` -> [{ addr, payload, noAck }]
    this.receivers = new Map(); // `nrf24:${ch}` -> SimulatedNrf24Receiver[]
  }

  attachReceiver(receiver) {
    const space = `nrf24:${receiver.rfChannel}`;
    if (!this.receivers.has(space)) this.receivers.set(space, []);
    this.receivers.get(space).push(receiver);
  }

  onBytes(frame) {
    if (frame.length < 3 || frame[0] !== 0xb5) return null;
    const sub = frame[1];
    const plen = frame[2];
    const payload = frame.subarray(3, 3 + plen);
    if (sub === 0x01 || sub === 0x02 || sub === 0x03 || sub === 0x04 || sub === 0x10) {
      this.advFrames.push({ sub, payload: Buffer.from(payload) });
    } else if ((sub === 0x20 || sub === 0x22) && plen > 6) {
      const noAck = sub === 0x22;
      const rfCh = payload[0] & 0x7f;
      const addr = Buffer.from(payload.subarray(1, 6));
      const data = Buffer.from(payload.subarray(6));
      const space = `nrf24:${rfCh}`;
      if (!this.nrf24Spaces.has(space)) this.nrf24Spaces.set(space, []);
      this.nrf24Spaces.get(space).push({ addr, payload: data, noAck });

      const listeners = this.receivers.get(space) || [];
      const replies = [];
      for (const rx of listeners) {
        const rep = rx.receive({ rfCh, addr, payload: data, noAck });
        if (rep) replies.push(rep);
      }
      if (replies.length > 0) {
        return Buffer.concat(replies);
      }
    }
    return null;
  }
}

/**
 * ScratchLink JSON-RPC 2.0 BLE session wrapper around the compiled C11 ESP32 bridge core.
 */
export class VirtualEsp32Bridge {
  constructor({ mode, mtu = 23, hub, cliPath = DEFAULT_SIM_CLI, name } = {}) {
    this.mode = mode;
    this.mtu = mtu;
    this.hub = hub;
    this.cliPath = cliPath;
    this.peripheralId = `esp32-sim-${mode}`;
    this.name = name || `BW-${mode.toUpperCase()}-SIM0`;
    this.connected = false;
    this.subscriptions = new Set();
    this.notifications = [];
    this.proc = null;
    this.rl = null;
    this._pending = null;
  }

  async start() {
    this.proc = spawn(this.cliPath, [], { stdio: ['pipe', 'pipe', 'inherit'] });
    this.rl = createInterface({ input: this.proc.stdout });
    this.rl.on('line', (line) => this._handleCliLine(line));
    await this._cmd(`INIT ${this.mode} ${this.mtu}`);
    await this._cmd('LINK 3 -48');
  }

  async stop() {
    if (this.rl) this.rl.close();
    if (this.proc) {
      this.proc.stdin.end();
      await new Promise((resolve) => this.proc.once('close', resolve));
    }
  }

  _handleCliLine(line) {
    if (line.startsWith('HUB_TX ')) {
      const hex = line.slice(7).trim();
      const buf = Buffer.from(hex, 'hex');
      if (this._pending) this._pending.hubTx.push(buf);
    } else if (line.startsWith('BLE_TX ')) {
      const hex = line.slice(7).trim();
      const buf = Buffer.from(hex, 'hex');
      this._emitCharNotify(BW_GATT.CHAR_TX_UUID, buf);
    } else if (line.startsWith('CTRL_TX ')) {
      const hex = line.slice(8).trim();
      const buf = Buffer.from(hex, 'hex');
      this._emitCharNotify(BW_GATT.CHAR_CTRL_UUID, buf);
    } else if (line.startsWith('PF_DELAYS ')) {
      if (this._pending) {
        this._pending.extra.pfDelays = line
          .slice(10)
          .trim()
          .split(/\s+/)
          .map((n) => Number.parseInt(n, 10));
      }
    } else if (line.startsWith('PF_WORD ')) {
      const [wordHex, countStr] = line.slice(8).trim().split(/\s+/);
      if (this._pending) {
        this._pending.extra.pfWord = Number.parseInt(wordHex, 16);
        this._pending.extra.pulseCount = Number.parseInt(countStr, 10);
      }
    } else if (line.startsWith('MK_ADV ')) {
      if (this._pending) {
        this._pending.extra.mkAdv = Buffer.from(line.slice(7).trim(), 'hex');
      }
    } else if (line.startsWith('XN_PKT ')) {
      if (this._pending) {
        this._pending.extra.xnPkt = Buffer.from(line.slice(7).trim(), 'hex');
      }
    } else if (line.startsWith('XN_DEC ')) {
      const [addrHex, payHex] = line.slice(7).trim().split(/\s+/);
      if (this._pending) {
        this._pending.extra.xnAddr = Buffer.from(addrHex, 'hex');
        this._pending.extra.xnPayload = Buffer.from(payHex, 'hex');
      }
    } else if (line.startsWith('OK ')) {
      const ret = Number.parseInt(line.slice(3).trim(), 10);
      if (this._pending) {
        const p = this._pending;
        this._pending = null;
        p.resolve({ ret, hubTx: p.hubTx, ...p.extra });
      }
    }
  }

  _emitCharNotify(characteristicId, buf) {
    if (!this.subscriptions.has(characteristicId)) return;
    this.notifications.push({
      jsonrpc: '2.0',
      method: 'characteristicDidChange',
      params: {
        serviceId: BW_GATT.SERVICE_UUID,
        characteristicId,
        message: buf.toString('base64'),
        encoding: 'base64',
      },
    });
  }

  _cmd(text) {
    return new Promise((resolve) => {
      this._pending = { resolve, hubTx: [], extra: {} };
      this.proc.stdin.write(`${text}\n`);
    });
  }

  /** Direct C11 firmware codec helpers exposed for simulation verification. */
  async queryPfTiming(channel) {
    const res = await this._cmd(`PF_TIMING ${channel}`);
    return res.pfDelays;
  }

  async roundTripPfPulses(word) {
    return this._cmd(`PF_PULSES ${word.toString(16).padStart(4, '0')}`);
  }

  async buildMk4Adv(speeds) {
    const res = await this._cmd(`MK4_ADV ${speeds.join(' ')}`);
    return res.mkAdv;
  }

  async buildMk6Adv(moduleIndex, speeds) {
    const res = await this._cmd(`MK6_ADV ${moduleIndex} ${speeds.join(' ')}`);
    return res.mkAdv;
  }

  async encodeXn297(addr, payload) {
    const res = await this._cmd(
      `XN297_ENCODE ${Buffer.from(addr).toString('hex')} ${Buffer.from(payload).toString('hex')}`,
    );
    return res.xnPkt;
  }

  async decodeXn297(pkt) {
    return this._cmd(`XN297_DECODE ${Buffer.from(pkt).toString('hex')}`);
  }

  /** Inject raw bytes directly from the downstream hub (useful for fault/noise injection). */
  async injectHubRx(rawBytes, { flushRcx = false } = {}) {
    const res = await this._cmd(`HUB_RX ${Buffer.from(rawBytes).toString('hex')}`);
    if (flushRcx && (this.mode === 'rcx' || this.mode === 'ir_dual')) {
      await this._cmd('FLUSH_RCX hub');
    }
    return res;
  }

  /**
   * Dispatch a Brickwright ScratchLink JSON-RPC 2.0 BLE request.
   */
  async dispatch(req) {
    const { id, method, params = {} } = req;
    if (method === 'discover') {
      const filters = params.filters || [];
      const matches =
        filters.length === 0 ||
        filters.some((f) => (f.services || []).includes(BW_GATT.SERVICE_UUID));
      if (matches) {
        this.notifications.push({
          jsonrpc: '2.0',
          method: 'didDiscoverPeripheral',
          params: { peripheralId: this.peripheralId, name: this.name, rssi: -48 },
        });
      }
      return { jsonrpc: '2.0', id, result: null };
    }

    if (method === 'connect') {
      if (params.peripheralId !== this.peripheralId) {
        return { jsonrpc: '2.0', id, error: { code: -32001, message: 'unknown peripheralId' } };
      }
      this.connected = true;
      return { jsonrpc: '2.0', id, result: null };
    }

    if (method === 'getServices') {
      return {
        jsonrpc: '2.0',
        id,
        result: [
          {
            uuid: BW_GATT.SERVICE_UUID,
            characteristics: [
              { uuid: BW_GATT.CHAR_RX_UUID, properties: ['write', 'writeWithoutResponse'] },
              { uuid: BW_GATT.CHAR_TX_UUID, properties: ['notify'] },
              { uuid: BW_GATT.CHAR_CTRL_UUID, properties: ['read', 'write', 'notify'] },
            ],
          },
        ],
      };
    }

    if (method === 'startNotifications') {
      const { serviceId, characteristicId } = params;
      if (
        serviceId !== BW_GATT.SERVICE_UUID ||
        (characteristicId !== BW_GATT.CHAR_TX_UUID && characteristicId !== BW_GATT.CHAR_CTRL_UUID)
      ) {
        return {
          jsonrpc: '2.0',
          id,
          error: { code: -32000, message: 'characteristic unavailable' },
        };
      }
      this.subscriptions.add(characteristicId);
      return { jsonrpc: '2.0', id, result: null };
    }

    if (method === 'write') {
      const { characteristicId, message, encoding = 'base64' } = params;
      const bytes = Buffer.from(message, encoding);
      if (characteristicId === BW_GATT.CHAR_CTRL_UUID) {
        await this._cmd(`CTRL_WRITE ${bytes.toString('hex')}`);
        return { jsonrpc: '2.0', id, result: bytes.length };
      }
      if (characteristicId === BW_GATT.CHAR_RX_UUID) {
        // Chunk writes at ATT MTU - 3 just like CoreBluetooth / btleplug
        const maxChunk = Math.max(20, this.mtu - 3);
        const hubOut = [];
        for (let off = 0; off < bytes.length; off += maxChunk) {
          const slice = bytes.subarray(off, off + maxChunk);
          const { hubTx } = await this._cmd(`BLE_RX ${slice.toString('hex')}`);
          hubOut.push(...hubTx);
        }
        if (this.mode === 'rcx' || this.mode === 'ir_dual') {
          const { hubTx } = await this._cmd('FLUSH_RCX ble');
          hubOut.push(...hubTx);
        }
        for (const frame of hubOut) {
          const reply = this.hub ? this.hub.onBytes(frame) : null;
          if (reply && reply.length > 0) {
            await this._cmd(`HUB_RX ${reply.toString('hex')}`);
            if (this.mode === 'rcx' || this.mode === 'ir_dual') {
              await this._cmd('FLUSH_RCX hub');
            }
          }
        }
        return { jsonrpc: '2.0', id, result: bytes.length };
      }
    }

    return { jsonrpc: '2.0', id, error: { code: -32601, message: `unknown method: ${method}` } };
  }

  drainNotifications(characteristicId = null) {
    if (!characteristicId) {
      const out = this.notifications.slice();
      this.notifications.length = 0;
      return out;
    }
    const matched = [];
    const kept = [];
    for (const n of this.notifications) {
      if (n.method === 'characteristicDidChange' && n.params.characteristicId === characteristicId) {
        matched.push(Buffer.from(n.params.message, 'base64'));
      } else {
        kept.push(n);
      }
    }
    this.notifications = kept;
    return matched;
  }
}
