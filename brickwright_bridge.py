#!/usr/bin/env python3
"""
Brickwright Unified Desktop Bridge (`brickwright_bridge.py`)

Consolidates the desktop Python LEGO bridges into a single, maintained CLI
supporting:
  - Hubs: EV3, NXT, RCX, SPIKE Prime/Essential, Boost, Powered Up, WeDo 2.0
  - Shared streaming protocol framing (length-prefixed EV3/NXT, RCX 38 kHz IR
    with half-duplex echo suppression, SPIKE JSON/REPL lines, LWP3 Boost/
    Powered Up varint frames, WeDo 2.0 BLE frames)
  - Bounded backpressure queues (item + byte caps with configurable overflow
    policies: drop_oldest, drop_newest, block) to prevent unbounded memory
    growth on slow BLE, Classic Bluetooth, or WebSocket links
  - Optional mDNS / Zeroconf (`_brickwright._tcp.local.`) LAN advertisement so
    iPad/tablet clients auto-discover a Mac/PC/Raspberry Pi bridge without
    typing IP addresses (graceful fallback when `zeroconf` is not installed)
  - Direct WebSocket mode (single multiplexed port or legacy multi-port) and
    Scratch Link JSON-RPC 2.0 mode
"""

from __future__ import annotations

import argparse
import asyncio
import base64
import json
import logging
import platform
import socket
import struct
import sys
import time
from collections import deque
from dataclasses import dataclass, field
from enum import Enum
from typing import Any, Callable, Iterable, Sequence

__version__ = "1.0.0"

MDNS_SERVICE_TYPE = "_brickwright._tcp.local."
DEFAULT_WS_PORT = 8080
DEFAULT_SCRATCHLINK_PORT = 20110

LEGACY_HUB_PORTS: dict[str, int] = {
    "nxt": 8080,
    "spike": 8081,
    "boost": 8082,
    "ev3": 8083,
    "rcx": 8084,
    "poweredup": 8085,
    "wedo2": 8086,
}

# BLE GATT UUIDs for LEGO BLE hubs
BLE_UUIDS: dict[str, dict[str, str]] = {
    "boost": {
        "service": "00001623-1212-efde-1623-785feabcd123",
        "characteristic": "00001624-1212-efde-1623-785feabcd123",
    },
    "poweredup": {
        "service": "00001623-1212-efde-1623-785feabcd123",
        "characteristic": "00001624-1212-efde-1623-785feabcd123",
    },
    "wedo2": {
        "service": "00001523-1212-efde-1523-785feabcd123",
        "sensor_char": "00001560-1212-efde-1523-785feabcd123",
        "output_char": "00001565-1212-efde-1523-785feabcd123",
    },
}

logger = logging.getLogger("brickwright_bridge")


# ============================================================================
# OPTIONAL DEPENDENCY DETECTION (Graceful Degradation)
# ============================================================================


def detect_optional_dependencies() -> dict[str, bool]:
    """Probe optional runtime dependencies without crashing if absent."""
    deps: dict[str, bool] = {}
    for key, mod_name in (
        ("websockets", "websockets"),
        ("pyserial", "serial"),
        ("bleak", "bleak"),
        ("zeroconf", "zeroconf"),
        ("pybluez", "bluetooth"),
        ("cryptography", "cryptography"),
    ):
        try:
            __import__(mod_name)
            deps[key] = True
        except ImportError:
            deps[key] = False
    deps["native_bt"] = hasattr(socket, "AF_BLUETOOTH")
    return deps


# ============================================================================
# HUB TYPES & SHARED PROTOCOL FRAMING
# ============================================================================


class HubType(str, Enum):
    EV3 = "ev3"
    NXT = "nxt"
    RCX = "rcx"
    SPIKE = "spike"
    BOOST = "boost"
    POWERED_UP = "poweredup"
    WEDO2 = "wedo2"

    @classmethod
    def normalize(cls, value: str) -> HubType:
        key = value.strip().lower().replace("-", "").replace("_", "")
        aliases = {
            "ev3": cls.EV3,
            "nxt": cls.NXT,
            "rcx": cls.RCX,
            "spike": cls.SPIKE,
            "spikeprime": cls.SPIKE,
            "boost": cls.BOOST,
            "poweredup": cls.POWERED_UP,
            "pup": cls.POWERED_UP,
            "lwp3": cls.POWERED_UP,
            "wedo": cls.WEDO2,
            "wedo2": cls.WEDO2,
        }
        if key not in aliases:
            raise ValueError(f"Unsupported hub type: {value!r}")
        return aliases[key]


class BaseFramer:
    """Base interface for streaming protocol framers."""

    hub_type: HubType

    def __init__(self) -> None:
        self.frames_ok: int = 0
        self.frames_err: int = 0

    def reset(self) -> None:
        raise NotImplementedError

    def encode(self, payload: bytes) -> bytes:
        raise NotImplementedError

    def feed(self, data: bytes) -> list[bytes]:
        raise NotImplementedError

    def flush(self) -> list[bytes]:
        return []


class LengthPrefixedFramer(BaseFramer):
    """2-byte little-endian length-prefixed framing used by EV3 and NXT."""

    def __init__(self, hub_type: HubType, max_payload: int) -> None:
        super().__init__()
        self.hub_type = hub_type
        self.max_payload = max_payload
        self._buf = bytearray()

    def reset(self) -> None:
        self._buf.clear()

    def encode(self, payload: bytes) -> bytes:
        if not payload or len(payload) > self.max_payload:
            raise ValueError(
                f"{self.hub_type.value.upper()} payload length must be 1..{self.max_payload}, got {len(payload)}"
            )
        return struct.pack("<H", len(payload)) + payload

    def feed(self, data: bytes) -> list[bytes]:
        frames: list[bytes] = []
        self._buf.extend(data)
        while len(self._buf) >= 2:
            plen = struct.unpack_from("<H", self._buf, 0)[0]
            if plen == 0 or plen > self.max_payload:
                # Corrupt length header: drop 1 byte to resync
                self.frames_err += 1
                del self._buf[0]
                continue
            total = 2 + plen
            if len(self._buf) < total:
                break
            frame = bytes(self._buf[:total])
            del self._buf[:total]
            self.frames_ok += 1
            frames.append(frame)
        return frames


class Ev3Framer(LengthPrefixedFramer):
    """LEGO Mindstorms EV3 framing (2-byte LE length + up to 1024-byte payload)."""

    MAX_PAYLOAD = 1024

    def __init__(self) -> None:
        super().__init__(HubType.EV3, self.MAX_PAYLOAD)


class NxtFramer(LengthPrefixedFramer):
    """LEGO Mindstorms NXT framing (2-byte LE length + up to 64-byte telegram)."""

    MAX_PAYLOAD = 64

    def __init__(self) -> None:
        super().__init__(HubType.NXT, self.MAX_PAYLOAD)

    @staticmethod
    def build_keepalive() -> bytes:
        """Build an NXT KEEP_ALIVE no-reply telegram: [0x02, 0x00, 0x80, 0x0D]."""
        return b"\x02\x00\x80\x0d"


class RcxEchoFilter:
    """Half-duplex 38 kHz IR local TX echo suppressor for LEGO RCX."""

    def __init__(self, enabled: bool = True) -> None:
        self.enabled = enabled
        self._expected = bytearray()

    def reset(self) -> None:
        self._expected.clear()

    def record_tx(self, wire_frame: bytes) -> None:
        if self.enabled:
            self._expected.extend(wire_frame)

    def filter_rx(self, rx_bytes: bytes) -> bytes:
        if not self.enabled or not self._expected:
            return rx_bytes
        out = bytearray()
        for b in rx_bytes:
            if self._expected and b == self._expected[0]:
                del self._expected[0]
            else:
                # Divergence means the local echo ended (or was corrupted); pass remainder through.
                self._expected.clear()
                out.append(b)
        return bytes(out)


class RcxFramer(BaseFramer):
    """LEGO RCX 38 kHz IR framing: 0x55 0xFF 0x00 + (byte, ~byte)* + (sum, ~sum)."""

    PREAMBLE = b"\x55\xff\x00"
    MAX_WIRE_LEN = 128

    def __init__(self) -> None:
        super().__init__()
        self.hub_type = HubType.RCX
        self._buf = bytearray()
        self._in_frame = False

    def reset(self) -> None:
        self._buf.clear()
        self._in_frame = False

    def encode(self, payload: bytes) -> bytes:
        if not payload:
            raise ValueError("RCX payload cannot be empty")
        out = bytearray(self.PREAMBLE)
        checksum = 0
        for b in payload:
            checksum = (checksum + b) & 0xFF
            out.append(b)
            out.append((~b) & 0xFF)
        out.append(checksum)
        out.append((~checksum) & 0xFF)
        return bytes(out)

    @staticmethod
    def decode(wire: bytes) -> bytes:
        """Validate and decode a complete RCX wire frame into its logical payload."""
        if len(wire) < 7 or wire[:3] != RcxFramer.PREAMBLE or (len(wire) - 3) % 2 != 0:
            raise ValueError("Invalid RCX frame header or length")
        body = wire[3:]
        pairs = len(body) // 2
        if pairs < 2:
            raise ValueError("RCX frame too short")
        decoded = bytearray()
        for i in range(pairs):
            val = body[2 * i]
            comp = body[2 * i + 1]
            if (val ^ comp) != 0xFF:
                raise ValueError(f"RCX complement mismatch at pair {i}")
            decoded.append(val)
        payload = bytes(decoded[:-1])
        expected_sum = sum(payload) & 0xFF
        if decoded[-1] != expected_sum:
            raise ValueError(
                f"RCX checksum mismatch: expected {expected_sum:#x}, got {decoded[-1]:#x}"
            )
        return payload

    def _try_validate_current(self) -> bytes | None:
        if len(self._buf) < 7:
            return None
        wire = bytes(self._buf)
        try:
            self.decode(wire)
            self.frames_ok += 1
            return wire
        except ValueError:
            self.frames_err += 1
            return None

    def feed(self, data: bytes) -> list[bytes]:
        frames: list[bytes] = []
        for b in data:
            self._buf.append(b)
            if not self._in_frame:
                if len(self._buf) >= 3 and bytes(self._buf[-3:]) == self.PREAMBLE:
                    self._buf = bytearray(self.PREAMBLE)
                    self._in_frame = True
                elif len(self._buf) > 3:
                    del self._buf[:-2]
                continue

            # Detect start of a back-to-back next frame (`55 FF 00`)
            if len(self._buf) >= 6 and bytes(self._buf[-3:]) == self.PREAMBLE:
                candidate = bytes(self._buf[:-3])
                self._buf = bytearray(self.PREAMBLE)
                try:
                    self.decode(candidate)
                    self.frames_ok += 1
                    frames.append(candidate)
                except ValueError:
                    self.frames_err += 1
                continue

            if len(self._buf) > self.MAX_WIRE_LEN:
                self.frames_err += 1
                self.reset()
        return frames

    def flush(self) -> list[bytes]:
        """Flush buffered RCX frame after an inter-frame idle gap (~15 ms)."""
        if not self._in_frame:
            return []
        frame = self._try_validate_current()
        self.reset()
        return [frame] if frame is not None else []


class SpikeFramer(BaseFramer):
    """LEGO SPIKE Prime / Essential newline-delimited JSON-RPC / REPL framing."""

    MAX_LINE_LEN = 16384

    def __init__(self) -> None:
        super().__init__()
        self.hub_type = HubType.SPIKE
        self._buf = bytearray()

    def reset(self) -> None:
        self._buf.clear()

    def encode(self, payload: bytes) -> bytes:
        if payload.endswith(b"\r") or payload.endswith(b"\n"):
            return payload
        return payload + b"\r"

    def feed(self, data: bytes) -> list[bytes]:
        frames: list[bytes] = []
        for b in data:
            if b in (0x0D, 0x0A):
                if self._buf:
                    frames.append(bytes(self._buf))
                    self.frames_ok += 1
                    self._buf.clear()
            else:
                self._buf.append(b)
                if len(self._buf) > self.MAX_LINE_LEN:
                    self.frames_err += 1
                    self._buf.clear()
        return frames


class Lwp3Framer(BaseFramer):
    """LEGO Wireless Protocol 3.0 framing (Boost & Powered Up)."""

    MAX_FRAME_LEN = 1024

    def __init__(self, hub_type: HubType = HubType.POWERED_UP) -> None:
        super().__init__()
        self.hub_type = hub_type
        self._buf = bytearray()

    def reset(self) -> None:
        self._buf.clear()

    def encode(self, payload: bytes) -> bytes:
        """Wrap an LWP3 message body (hub_id + msg_type + data) with its 1- or 2-byte length header."""
        if not payload:
            raise ValueError("LWP3 payload cannot be empty")
        total_1 = 1 + len(payload)
        if total_1 < 0x80:
            return bytes([total_1]) + payload
        total_2 = 2 + len(payload)
        if total_2 > self.MAX_FRAME_LEN:
            raise ValueError(f"LWP3 frame exceeds max length {self.MAX_FRAME_LEN}")
        lo = (total_2 & 0x7F) | 0x80
        hi = (total_2 >> 7) & 0x7F
        return bytes([lo, hi]) + payload

    def feed(self, data: bytes) -> list[bytes]:
        frames: list[bytes] = []
        self._buf.extend(data)
        while self._buf:
            b0 = self._buf[0]
            if b0 & 0x80:
                if len(self._buf) < 2:
                    break
                total = (b0 & 0x7F) | ((self._buf[1] & 0x7F) << 7)
                min_len = 3
            else:
                total = b0
                min_len = 2
            if total < min_len or total > self.MAX_FRAME_LEN:
                self.frames_err += 1
                del self._buf[0]
                continue
            if len(self._buf) < total:
                break
            frame = bytes(self._buf[:total])
            del self._buf[:total]
            self.frames_ok += 1
            frames.append(frame)
        return frames


class WeDo2Framer(BaseFramer):
    """LEGO WeDo 2.0 BLE characteristic packet framer (pass-through per GATT write/notify)."""

    MAX_PACKET_LEN = 20

    def __init__(self) -> None:
        super().__init__()
        self.hub_type = HubType.WEDO2

    def reset(self) -> None:
        pass

    def encode(self, payload: bytes) -> bytes:
        if not payload or len(payload) > self.MAX_PACKET_LEN:
            raise ValueError(
                f"WeDo 2.0 packet length must be 1..{self.MAX_PACKET_LEN}, got {len(payload)}"
            )
        return payload

    def feed(self, data: bytes) -> list[bytes]:
        if not data:
            return []
        if len(data) > self.MAX_PACKET_LEN:
            self.frames_err += 1
            return []
        self.frames_ok += 1
        return [bytes(data)]


def create_framer(hub_type: HubType | str) -> BaseFramer:
    """Instantiate the protocol framer for the given hub type."""
    ht = hub_type if isinstance(hub_type, HubType) else HubType.normalize(hub_type)
    if ht == HubType.EV3:
        return Ev3Framer()
    if ht == HubType.NXT:
        return NxtFramer()
    if ht == HubType.RCX:
        return RcxFramer()
    if ht == HubType.SPIKE:
        return SpikeFramer()
    if ht == HubType.BOOST:
        return Lwp3Framer(HubType.BOOST)
    if ht == HubType.POWERED_UP:
        return Lwp3Framer(HubType.POWERED_UP)
    if ht == HubType.WEDO2:
        return WeDo2Framer()
    raise ValueError(f"No framer registered for {ht}")


# ============================================================================
# BOUNDED BACKPRESSURE QUEUE
# ============================================================================


@dataclass
class QueueStats:
    enqueued: int = 0
    dequeued: int = 0
    dropped: int = 0
    high_water_items: int = 0
    high_water_bytes: int = 0


class BoundedBackpressureQueue:
    """
    Bounded async byte-frame queue with item and byte limits.

    Prevents unbounded memory growth when a slow BLE, Classic Bluetooth, or
    WebSocket link falls behind the producer.

    Overflow policies:
      - ``drop_oldest``: evict oldest queued frame(s) until the new frame fits
        (ideal for motor/sensor telemetry streams).
      - ``drop_newest``: reject the incoming frame and return ``False``.
      - ``block``: suspend ``put()`` until consumer drains enough capacity.
    """

    VALID_POLICIES = ("drop_oldest", "drop_newest", "block")

    def __init__(
        self,
        max_items: int = 64,
        max_bytes: int = 65536,
        overflow_policy: str = "drop_oldest",
    ) -> None:
        if max_items < 1:
            raise ValueError("max_items must be >= 1")
        if max_bytes < 1:
            raise ValueError("max_bytes must be >= 1")
        if overflow_policy not in self.VALID_POLICIES:
            raise ValueError(
                f"overflow_policy must be one of {self.VALID_POLICIES}, got {overflow_policy!r}"
            )
        self.max_items = max_items
        self.max_bytes = max_bytes
        self.overflow_policy = overflow_policy

        self._items: deque[bytes] = deque()
        self._current_bytes: int = 0
        self._not_empty = asyncio.Event()
        self._not_full = asyncio.Event()
        self._not_full.set()
        self.stats = QueueStats()

    @property
    def current_items(self) -> int:
        return len(self._items)

    @property
    def current_bytes(self) -> int:
        return self._current_bytes

    def _fits(self, size: int) -> bool:
        return (len(self._items) + 1 <= self.max_items) and (
            self._current_bytes + size <= self.max_bytes
        )

    def _update_events(self) -> None:
        if self._items:
            self._not_empty.set()
        else:
            self._not_empty.clear()

        if len(self._items) < self.max_items and self._current_bytes < self.max_bytes:
            self._not_full.set()
        else:
            self._not_full.clear()

    def put_nowait(self, frame: bytes) -> bool:
        """Synchronously enqueue a frame according to the overflow policy."""
        size = len(frame)
        if size > self.max_bytes:
            self.stats.dropped += 1
            return False

        if not self._fits(size):
            if self.overflow_policy == "drop_newest":
                self.stats.dropped += 1
                return False
            if self.overflow_policy == "drop_oldest":
                while self._items and not self._fits(size):
                    evicted = self._items.popleft()
                    self._current_bytes -= len(evicted)
                    self.stats.dropped += 1
            else:
                raise asyncio.QueueFull("BoundedBackpressureQueue is full")

        self._items.append(frame)
        self._current_bytes += size
        self.stats.enqueued += 1
        if len(self._items) > self.stats.high_water_items:
            self.stats.high_water_items = len(self._items)
        if self._current_bytes > self.stats.high_water_bytes:
            self.stats.high_water_bytes = self._current_bytes
        self._update_events()
        return True

    async def put(self, frame: bytes, timeout: float | None = None) -> bool:
        """Asynchronously enqueue a frame, blocking if policy is 'block'."""
        size = len(frame)
        if size > self.max_bytes:
            self.stats.dropped += 1
            return False

        if self.overflow_policy != "block":
            return self.put_nowait(frame)

        deadline = (time.monotonic() + timeout) if timeout is not None else None
        while not self._fits(size):
            self._not_full.clear()
            if deadline is not None:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    self.stats.dropped += 1
                    return False
                try:
                    await asyncio.wait_for(self._not_full.wait(), timeout=remaining)
                except asyncio.TimeoutError:
                    self.stats.dropped += 1
                    return False
            else:
                await self._not_full.wait()

        return self.put_nowait(frame)

    def get_nowait(self) -> bytes:
        if not self._items:
            raise asyncio.QueueEmpty("BoundedBackpressureQueue is empty")
        item = self._items.popleft()
        self._current_bytes -= len(item)
        self.stats.dequeued += 1
        self._update_events()
        return item

    async def get(self, timeout: float | None = None) -> bytes:
        while not self._items:
            if timeout is not None:
                await asyncio.wait_for(self._not_empty.wait(), timeout=timeout)
            else:
                await self._not_empty.wait()
        return self.get_nowait()

    def clear(self) -> int:
        cleared = len(self._items)
        self._items.clear()
        self._current_bytes = 0
        self._update_events()
        return cleared


# ============================================================================
# mDNS / ZEROCONF ADVERTISEMENT (`_brickwright._tcp.local.`)
# ============================================================================


def detect_lan_ip() -> str:
    """Best-effort detection of the primary non-loopback LAN IPv4 address."""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("192.0.2.1", 80))
            ip = s.getsockname()[0]
            if ip and not ip.startswith("127."):
                return ip
    except OSError:
        pass
    try:
        host_ip = socket.gethostbyname(socket.gethostname())
        if host_ip:
            return host_ip
    except OSError:
        pass
    return "127.0.0.1"


class MdnsAdvertiser:
    """
    Advertises this desktop bridge over mDNS / Zeroconf as
    ``_brickwright._tcp.local.`` so tablets (iPadOS / Android) auto-discover
    the LAN bridge without typing IP addresses.

    Uses ``zeroconf`` when installed and falls back gracefully if absent.
    """

    def __init__(
        self,
        port: int,
        hubs: Sequence[str],
        mode: str = "ws",
        use_tls: bool = False,
        instance_name: str | None = None,
        host_ip: str | None = None,
        zeroconf_factory: Callable[[], Any] | None = None,
        service_info_factory: Callable[..., Any] | None = None,
    ) -> None:
        self.port = port
        self.hubs = [str(h) for h in hubs]
        self.mode = mode
        self.use_tls = use_tls
        hostname = socket.gethostname().split(".")[0] or "brickwright"
        self.instance_name = instance_name or f"Brickwright Bridge ({hostname})"
        self.host_ip = host_ip or detect_lan_ip()
        self._zeroconf_factory = zeroconf_factory
        self._service_info_factory = service_info_factory

        self._zc: Any = None
        self._info: Any = None
        self.active: bool = False
        self.fallback_reason: str | None = None

    def build_txt_properties(self) -> dict[str, str]:
        return {
            "version": __version__,
            "mode": self.mode,
            "proto": "wss" if self.use_tls else "ws",
            "hubs": ",".join(self.hubs),
            "platform": platform.system().lower(),
        }

    def start(self) -> bool:
        """Start mDNS advertisement. Returns True if active, False on fallback."""
        zc_cls = self._zeroconf_factory
        info_cls = self._service_info_factory
        if zc_cls is None or info_cls is None:
            try:
                from zeroconf import ServiceInfo, Zeroconf

                zc_cls = zc_cls or Zeroconf
                info_cls = info_cls or ServiceInfo
            except ImportError:
                self.fallback_reason = "zeroconf package not installed"
                logger.info(
                    "mDNS discovery disabled (%s). Install with: pip install zeroconf",
                    self.fallback_reason,
                )
                self.active = False
                return False

        try:
            full_name = f"{self.instance_name}.{MDNS_SERVICE_TYPE}"
            server_host = (
                f"{socket.gethostname().split('.')[0] or 'brickwright'}.local."
            )
            packed_ip = socket.inet_aton(self.host_ip)
            self._info = info_cls(
                MDNS_SERVICE_TYPE,
                full_name,
                addresses=[packed_ip],
                port=self.port,
                properties=self.build_txt_properties(),
                server=server_host,
            )
            self._zc = zc_cls()
            self._zc.register_service(self._info)
            self.active = True
            self.fallback_reason = None
            logger.info(
                "Advertising mDNS service %s at %s:%d (hubs=%s)",
                full_name,
                self.host_ip,
                self.port,
                ",".join(self.hubs),
            )
            return True
        except Exception as exc:
            self.fallback_reason = str(exc)
            logger.warning(
                "mDNS advertisement unavailable (%s); continuing without mDNS", exc
            )
            self.stop()
            return False

    def stop(self) -> None:
        """Unregister the mDNS service and close Zeroconf cleanly."""
        if self._zc is not None:
            try:
                if self._info is not None and self.active:
                    self._zc.unregister_service(self._info)
            except Exception:
                pass
            try:
                self._zc.close()
            except Exception:
                pass
        self._zc = None
        self._info = None
        self.active = False


# ============================================================================
# SESSION & BRIDGE SERVER
# ============================================================================


@dataclass
class BridgeConfig:
    host: str = "0.0.0.0"
    port: int = DEFAULT_WS_PORT
    mode: str = "ws"  # "ws" | "scratchlink"
    protocol_mode: str = "raw"  # "raw" | "normalized"
    hubs: list[HubType] = field(
        default_factory=lambda: [
            HubType.EV3,
            HubType.NXT,
            HubType.RCX,
            HubType.SPIKE,
            HubType.BOOST,
            HubType.POWERED_UP,
            HubType.WEDO2,
        ]
    )
    multi_port: bool = False
    use_ssl: bool = False
    mdns_enabled: bool = True
    mdns_name: str | None = None
    queue_max_items: int = 64
    queue_max_bytes: int = 65536
    overflow_policy: str = "drop_oldest"
    auto_reconnect: bool = True
    hot_swap: bool = True
    debug: bool = False
    stats: bool = False
    stats_interval: int = 0


class HubBridgeSession:
    """Per-hub framing + bounded TX/RX backpressure queues."""

    def __init__(self, hub_type: HubType, config: BridgeConfig) -> None:
        self.hub_type = hub_type
        self.framer = create_framer(hub_type)
        self.echo_filter = RcxEchoFilter(enabled=(hub_type == HubType.RCX))
        self.tx_queue = BoundedBackpressureQueue(
            max_items=config.queue_max_items,
            max_bytes=config.queue_max_bytes,
            overflow_policy=config.overflow_policy,
        )
        self.rx_queue = BoundedBackpressureQueue(
            max_items=config.queue_max_items,
            max_bytes=config.queue_max_bytes,
            overflow_policy=config.overflow_policy,
        )

    def handle_client_bytes(self, raw: bytes) -> list[bytes]:
        """Parse incoming client bytes into protocol frames and enqueue to TX queue."""
        frames = self.framer.feed(raw)
        accepted: list[bytes] = []
        for frame in frames:
            if self.hub_type == HubType.RCX:
                self.echo_filter.record_tx(frame)
            if self.tx_queue.put_nowait(frame):
                accepted.append(frame)
        return accepted

    def handle_hub_bytes(self, raw: bytes) -> list[bytes]:
        """Apply RCX echo filter (if applicable), parse frames, and enqueue to RX queue."""
        filtered = (
            self.echo_filter.filter_rx(raw) if self.hub_type == HubType.RCX else raw
        )
        frames = self.framer.feed(filtered)
        accepted: list[bytes] = []
        for frame in frames:
            if self.rx_queue.put_nowait(frame):
                accepted.append(frame)
        return accepted

    def snapshot_stats(self) -> dict[str, Any]:
        return {
            "hub": self.hub_type.value,
            "frames_ok": self.framer.frames_ok,
            "frames_err": self.framer.frames_err,
            "tx_enqueued": self.tx_queue.stats.enqueued,
            "tx_dropped": self.tx_queue.stats.dropped,
            "rx_enqueued": self.rx_queue.stats.enqueued,
            "rx_dropped": self.rx_queue.stats.dropped,
        }


class BrickwrightBridgeServer:
    """Unified WebSocket / ScratchLink server with mDNS advertisement and bounded queues."""

    def __init__(self, config: BridgeConfig) -> None:
        self.config = config
        self.deps = detect_optional_dependencies()
        self.sessions: dict[HubType, HubBridgeSession] = {
            h: HubBridgeSession(h, config) for h in config.hubs
        }
        self.mdns: MdnsAdvertiser | None = None
        if config.mdns_enabled:
            self.mdns = MdnsAdvertiser(
                port=config.port,
                hubs=[h.value for h in config.hubs],
                mode=config.mode,
                use_tls=config.use_ssl,
                instance_name=config.mdns_name,
            )

    def _resolve_hub_from_path(self, path: str, fallback: HubType) -> HubType:
        parts = [p for p in path.strip("/").split("/") if p]
        for candidate in reversed(parts):
            try:
                ht = HubType.normalize(candidate)
                if ht in self.sessions:
                    return ht
            except ValueError:
                continue
        return fallback

    async def handle_ws_client(self, websocket: Any, default_hub: HubType) -> None:
        path = getattr(websocket, "path", "") or getattr(
            getattr(websocket, "request", None), "path", ""
        )
        hub_type = self._resolve_hub_from_path(path, default_hub)
        session = self.sessions[hub_type]
        logger.info(
            "WebSocket client connected (hub=%s, path=%s)", hub_type.value, path or "/"
        )

        async def _pump_rx() -> None:
            while True:
                frame = await session.rx_queue.get()
                if self.config.protocol_mode == "normalized":
                    msg = json.dumps(
                        {
                            "hub": hub_type.value,
                            "encoding": "base64",
                            "data": base64.b64encode(frame).decode("ascii"),
                        }
                    )
                    await websocket.send(msg)
                else:
                    await websocket.send(frame)

        rx_task = asyncio.create_task(_pump_rx())
        try:
            async for message in websocket:
                if isinstance(message, bytes):
                    session.handle_client_bytes(message)
                else:
                    # Accept JSON-RPC (Scratch Link), normalized JSON, or base64 text
                    await self._handle_text_message(websocket, session, message)
        finally:
            rx_task.cancel()
            try:
                await rx_task
            except asyncio.CancelledError:
                pass
            logger.info("WebSocket client disconnected (hub=%s)", hub_type.value)

    async def _handle_text_message(
        self, websocket: Any, session: HubBridgeSession, message: str
    ) -> None:
        try:
            obj = json.loads(message)
        except json.JSONDecodeError:
            # Fallback: raw base64 or SPIKE line text
            if session.hub_type == HubType.SPIKE:
                session.handle_client_bytes(message.encode("utf-8"))
            else:
                try:
                    raw = base64.b64decode(message, validate=True)
                    session.handle_client_bytes(raw)
                except Exception:
                    logger.debug("Ignoring non-JSON, non-base64 text message")
            return

        if isinstance(obj, dict) and obj.get("jsonrpc") == "2.0":
            # Minimal Scratch Link JSON-RPC 2.0 status/write responder
            req_id = obj.get("id")
            method = obj.get("method")
            params = obj.get("params") or {}
            if method == "write" and "message" in params:
                enc = params.get("encoding", "base64")
                raw = (
                    base64.b64decode(params["message"])
                    if enc == "base64"
                    else str(params["message"]).encode("utf-8")
                )
                session.handle_client_bytes(raw)
                if req_id is not None:
                    await websocket.send(
                        json.dumps({"jsonrpc": "2.0", "id": req_id, "result": len(raw)})
                    )
            elif method == "getStatus":
                if req_id is not None:
                    await websocket.send(
                        json.dumps(
                            {
                                "jsonrpc": "2.0",
                                "id": req_id,
                                "result": {
                                    "version": __version__,
                                    "hubs": [h.value for h in self.config.hubs],
                                    "mdns": bool(self.mdns and self.mdns.active),
                                },
                            }
                        )
                    )
            elif req_id is not None:
                await websocket.send(
                    json.dumps({"jsonrpc": "2.0", "id": req_id, "result": None})
                )
            return

        if isinstance(obj, dict) and "data" in obj:
            raw = base64.b64decode(obj["data"])
            session.handle_client_bytes(raw)
        elif session.hub_type == HubType.SPIKE:
            session.handle_client_bytes((message + "\r").encode("utf-8"))

    async def serve_forever(self) -> None:
        if not self.deps.get("websockets"):
            raise RuntimeError(
                "The 'websockets' package is required. Install with: pip install websockets"
            )

        import websockets

        if self.mdns is not None:
            self.mdns.start()

        servers = []
        try:
            if self.config.multi_port:
                for hub_type in self.config.hubs:
                    port = LEGACY_HUB_PORTS.get(hub_type.value, self.config.port)
                    srv = await websockets.serve(
                        lambda ws, ht=hub_type: self.handle_ws_client(ws, ht),
                        self.config.host,
                        port,
                    )
                    servers.append((hub_type.value, port, srv))
                    logger.info(
                        "Listening on ws://%s:%d (hub=%s)",
                        self.config.host,
                        port,
                        hub_type.value,
                    )
            else:
                default_hub = self.config.hubs[0]
                srv = await websockets.serve(
                    lambda ws: self.handle_ws_client(ws, default_hub),
                    self.config.host,
                    self.config.port,
                )
                servers.append(("all", self.config.port, srv))
                logger.info(
                    "Listening on %s://%s:%d (hubs=%s)",
                    "wss" if self.config.use_ssl else "ws",
                    self.config.host,
                    self.config.port,
                    ",".join(h.value for h in self.config.hubs),
                )

            await asyncio.Future()  # run until cancelled
        finally:
            for _, _, srv in servers:
                srv.close()
                await srv.wait_closed()
            if self.mdns is not None:
                self.mdns.stop()


# ============================================================================
# CLI ARGUMENT PARSING & ENTRYPOINT
# ============================================================================


def build_arg_parser(prog: str | None = None) -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog=prog or "brickwright_bridge.py",
        description=(
            "Brickwright Unified Desktop Bridge — EV3, NXT, RCX, SPIKE, Boost, "
            "Powered Up, and WeDo 2.0 over WebSocket / Scratch Link with "
            "bounded backpressure queues and mDNS auto-discovery."
        ),
    )
    parser.add_argument(
        "--version", action="version", version=f"%(prog)s {__version__}"
    )
    parser.add_argument(
        "--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)"
    )
    parser.add_argument(
        "--port",
        type=int,
        default=None,
        help="WebSocket port (default: 8080 for ws mode, 20110 for scratchlink mode)",
    )
    parser.add_argument(
        "--mode",
        choices=["ws", "scratchlink"],
        default="ws",
        help="Server mode: direct WebSocket (ws) or Scratch Link JSON-RPC (scratchlink)",
    )
    parser.add_argument(
        "--multi-port",
        action="store_true",
        help="Open legacy per-hub WebSocket ports (NXT:8080, SPIKE:8081, Boost:8082, EV3:8083)",
    )
    parser.add_argument(
        "--hubs",
        "--device-filter",
        dest="hubs",
        nargs="+",
        choices=[
            "ev3",
            "nxt",
            "rcx",
            "spike",
            "boost",
            "poweredup",
            "wedo2",
            "microbit",
        ],
        help="Restrict enabled hub protocols (default: all LEGO hubs)",
    )
    parser.add_argument(
        "--protocol-mode",
        choices=["raw", "normalized"],
        default="raw",
        help="WebSocket payload mode: raw binary or normalized JSON",
    )
    parser.add_argument("--ssl", action="store_true", help="Enable TLS (wss://)")
    parser.add_argument(
        "--no-ssl",
        action="store_true",
        help="Disable TLS even in scratchlink mode",
    )
    parser.add_argument(
        "--no-mdns",
        action="store_true",
        help="Disable _brickwright._tcp.local. mDNS / Zeroconf advertisement",
    )
    parser.add_argument(
        "--mdns-name",
        default=None,
        help="Custom mDNS service instance name",
    )
    parser.add_argument(
        "--queue-max-items",
        type=int,
        default=64,
        help="Maximum frames buffered per TX/RX queue (default: 64)",
    )
    parser.add_argument(
        "--queue-max-bytes",
        type=int,
        default=65536,
        help="Maximum bytes buffered per TX/RX queue (default: 65536)",
    )
    parser.add_argument(
        "--overflow-policy",
        choices=list(BoundedBackpressureQueue.VALID_POLICIES),
        default="drop_oldest",
        help="Queue backpressure policy when full (default: drop_oldest)",
    )
    parser.add_argument(
        "--no-auto-reconnect",
        action="store_true",
        help="Disable automatic hub reconnection",
    )
    parser.add_argument(
        "--no-hot-swap",
        action="store_true",
        help="Disable hot-swap device scanning",
    )
    parser.add_argument(
        "--stats", action="store_true", help="Print session statistics on exit"
    )
    parser.add_argument(
        "--stats-interval",
        type=int,
        default=0,
        help="Print statistics every N seconds (0=disabled)",
    )
    parser.add_argument(
        "--debug", action="store_true", help="Enable verbose debug logging"
    )
    parser.add_argument(
        "--list-hubs",
        action="store_true",
        help="List supported hub protocols and detected optional dependencies, then exit",
    )
    return parser


def config_from_args(args: argparse.Namespace) -> BridgeConfig:
    port = args.port
    if port is None:
        port = (
            DEFAULT_SCRATCHLINK_PORT if args.mode == "scratchlink" else DEFAULT_WS_PORT
        )

    use_ssl = bool(args.ssl)
    if args.mode == "scratchlink" and not args.no_ssl:
        use_ssl = True
    if args.no_ssl:
        use_ssl = False

    if args.hubs:
        hubs = [HubType.normalize(h) for h in args.hubs if h != "microbit"]
        if not hubs:
            hubs = [HubType.POWERED_UP]
    else:
        hubs = list(HubType)

    return BridgeConfig(
        host=args.host,
        port=port,
        mode=args.mode,
        protocol_mode=args.protocol_mode,
        hubs=hubs,
        multi_port=bool(args.multi_port),
        use_ssl=use_ssl,
        mdns_enabled=not bool(args.no_mdns),
        mdns_name=args.mdns_name,
        queue_max_items=args.queue_max_items,
        queue_max_bytes=args.queue_max_bytes,
        overflow_policy=args.overflow_policy,
        auto_reconnect=not bool(args.no_auto_reconnect),
        hot_swap=not bool(args.no_hot_swap),
        debug=bool(args.debug),
        stats=bool(args.stats),
        stats_interval=args.stats_interval,
    )


def main(argv: Iterable[str] | None = None, prog: str | None = None) -> int:
    parser = build_arg_parser(prog=prog)
    args = parser.parse_args(list(argv) if argv is not None else None)

    logging.basicConfig(
        level=logging.DEBUG if args.debug else logging.INFO,
        format="%(asctime)s [%(levelname)s] %(message)s",
        datefmt="%H:%M:%S",
    )

    config = config_from_args(args)
    if args.list_hubs:
        deps = detect_optional_dependencies()
        print(f"Brickwright Unified Bridge v{__version__}")
        print("Supported hubs:", ", ".join(h.value for h in HubType))
        print("mDNS service:", MDNS_SERVICE_TYPE)
        print("Optional dependencies:", json.dumps(deps, sort_keys=True))
        return 0

    server = BrickwrightBridgeServer(config)
    try:
        asyncio.run(server.serve_forever())
    except KeyboardInterrupt:
        if config.stats:
            for session in server.sessions.values():
                logger.info("Stats %s", json.dumps(session.snapshot_stats()))
        return 0
    except RuntimeError as exc:
        logger.error("%s", exc)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
