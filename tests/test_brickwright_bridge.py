"""Unit tests for the unified brickwright_bridge.py CLI and legacy shims."""

import asyncio
import builtins
import io
import socket
import struct
import unittest
from contextlib import redirect_stdout
from unittest import mock

import brickwright_bridge as bb
import lego_bridge
import lego_bridge_unified
import universal_bridge
import universal_lego_bridge


class TestProtocolFramers(unittest.TestCase):
    """Verify streaming framing for EV3, NXT, RCX, SPIKE, Boost, Powered Up, WeDo 2.0."""

    def test_ev3_fragmented_reassembly_and_resync(self):
        framer = bb.create_framer("ev3")
        payload = bytes(range(1, 35))
        encoded = framer.encode(payload)
        self.assertEqual(struct.unpack_from("<H", encoded, 0)[0], len(payload))

        # Feed corrupt zero-length header byte followed by fragmented valid frame
        out = []
        out.extend(framer.feed(b"\x00\x00"))
        for i in range(0, len(encoded), 7):
            out.extend(framer.feed(encoded[i : i + 7]))

        self.assertEqual(out, [encoded])
        self.assertEqual(framer.frames_ok, 1)
        self.assertGreaterEqual(framer.frames_err, 1)

    def test_nxt_framing_and_keepalive(self):
        framer = bb.create_framer("nxt")
        ka = bb.NxtFramer.build_keepalive()
        self.assertEqual(ka, b"\x02\x00\x80\x0d")
        self.assertEqual(framer.feed(ka[:2]), [])
        self.assertEqual(framer.feed(ka[2:]), [ka])

        with self.assertRaises(ValueError):
            framer.encode(b"\x00" * 65)

    def test_rcx_codec_noise_resync_and_echo_suppression(self):
        framer = bb.create_framer("rcx")
        echo = bb.RcxEchoFilter(enabled=True)

        tx_wire = framer.encode(b"\x10")  # ALIVE
        reply_wire = framer.encode(b"\xef")
        self.assertEqual(bb.RcxFramer.decode(tx_wire), b"\x10")

        echo.record_tx(tx_wire)
        # Half-duplex IR line receives local TX echo + stray noise + actual brick reply
        rx_stream = tx_wire + b"\x99\xaa" + reply_wire
        filtered = echo.filter_rx(rx_stream)
        self.assertEqual(filtered, b"\x99\xaa" + reply_wire)

        self.assertEqual(framer.feed(filtered), [])
        flushed = framer.flush()
        self.assertEqual(flushed, [reply_wire])
        self.assertEqual(bb.RcxFramer.decode(flushed[0]), b"\xef")

    def test_spike_newline_framing(self):
        framer = bb.create_framer("spike")
        cmd = framer.encode(b'{"m":0,"p":{"battery":98}}')
        self.assertTrue(cmd.endswith(b"\r"))
        out = framer.feed(cmd[:10])
        self.assertEqual(out, [])
        out = framer.feed(cmd[10:] + b"print(1)\n")
        self.assertEqual(out, [b'{"m":0,"p":{"battery":98}}', b"print(1)"])

    def test_lwp3_boost_and_poweredup_1byte_and_2byte_lengths(self):
        for hub in ("boost", "poweredup"):
            framer = bb.create_framer(hub)
            short_frame = framer.encode(b"\x00\x01\x02\x03")
            self.assertEqual(short_frame[0], 5)
            self.assertEqual(framer.feed(short_frame[:2]), [])
            self.assertEqual(framer.feed(short_frame[2:]), [short_frame])

            # 2-byte varint length (>= 128 bytes total)
            long_payload = bytes([0x00, 0x81] + [0x5A] * 140)
            long_frame = framer.encode(long_payload)
            self.assertTrue(long_frame[0] & 0x80)
            out = []
            for i in range(0, len(long_frame), 20):
                out.extend(framer.feed(long_frame[i : i + 20]))
            self.assertEqual(out, [long_frame])

    def test_wedo2_packet_framing(self):
        framer = bb.create_framer("wedo2")
        pkt = framer.encode(b"\x01\x01\x01\x64")
        self.assertEqual(framer.feed(pkt), [pkt])
        with self.assertRaises(ValueError):
            framer.encode(b"\x00" * 21)


class TestBoundedBackpressureQueue(unittest.TestCase):
    """Verify bounded item/byte limits and overflow policies."""

    def test_drop_oldest_bounds_memory_under_flood(self):
        q = bb.BoundedBackpressureQueue(
            max_items=4, max_bytes=32, overflow_policy="drop_oldest"
        )
        for i in range(100):
            self.assertTrue(q.put_nowait(bytes([i]) * 8))

        self.assertLessEqual(q.current_items, 4)
        self.assertLessEqual(q.current_bytes, 32)
        self.assertEqual(q.stats.dropped, 96)
        self.assertEqual(q.stats.high_water_items, 4)
        self.assertEqual(q.stats.high_water_bytes, 32)

        drained = [q.get_nowait()[0] for _ in range(4)]
        self.assertEqual(drained, [96, 97, 98, 99])

    def test_drop_newest_rejects_when_full_or_oversized(self):
        q = bb.BoundedBackpressureQueue(
            max_items=2, max_bytes=10, overflow_policy="drop_newest"
        )
        self.assertTrue(q.put_nowait(b"12345"))
        self.assertTrue(q.put_nowait(b"67890"))
        self.assertFalse(q.put_nowait(b"x"))
        self.assertFalse(q.put_nowait(b"01234567890"))  # oversized (> max_bytes)
        self.assertEqual(q.stats.dropped, 2)
        self.assertEqual(q.get_nowait(), b"12345")
        self.assertEqual(q.get_nowait(), b"67890")

    def test_block_policy_waits_for_consumer_and_respects_timeout(self):
        async def _run():
            q = bb.BoundedBackpressureQueue(
                max_items=1, max_bytes=16, overflow_policy="block"
            )
            self.assertTrue(await q.put(b"first"))
            # Timeout when consumer doesn't drain
            self.assertFalse(await q.put(b"dropped", timeout=0.02))
            self.assertEqual(q.stats.dropped, 1)

            # Producer unblocks as soon as consumer reads
            async def _consumer():
                await asyncio.sleep(0.02)
                return await q.get()

            consumer_task = asyncio.create_task(_consumer())
            self.assertTrue(await q.put(b"second", timeout=0.5))
            first = await consumer_task
            second = q.get_nowait()
            return first, second

        first, second = asyncio.run(_run())
        self.assertEqual(first, b"first")
        self.assertEqual(second, b"second")


class TestMdnsAdvertiser(unittest.TestCase):
    """Verify _brickwright._tcp.local. mDNS registration and graceful fallback."""

    def test_mdns_registers_and_unregisters_with_mock_zeroconf(self):
        events = []

        class FakeServiceInfo:
            def __init__(self, stype, name, addresses, port, properties, server):
                self.stype = stype
                self.name = name
                self.addresses = addresses
                self.port = port
                self.properties = properties
                self.server = server

        class FakeZeroconf:
            def register_service(self, info):
                events.append(("register", info))

            def unregister_service(self, info):
                events.append(("unregister", info))

            def close(self):
                events.append(("close", None))

        adv = bb.MdnsAdvertiser(
            port=8080,
            hubs=["ev3", "nxt", "rcx"],
            mode="ws",
            instance_name="Lab Bridge",
            host_ip="192.168.1.50",
            zeroconf_factory=FakeZeroconf,
            service_info_factory=FakeServiceInfo,
        )
        self.assertTrue(adv.start())
        self.assertTrue(adv.active)
        self.assertEqual(len(events), 1)
        reg_type, info = events[0]
        self.assertEqual(reg_type, "register")
        self.assertEqual(info.stype, "_brickwright._tcp.local.")
        self.assertEqual(info.name, "Lab Bridge._brickwright._tcp.local.")
        self.assertEqual(info.addresses, [socket.inet_aton("192.168.1.50")])
        self.assertEqual(info.port, 8080)
        self.assertEqual(info.properties["hubs"], "ev3,nxt,rcx")
        self.assertEqual(info.properties["proto"], "ws")

        adv.stop()
        self.assertFalse(adv.active)
        self.assertEqual([e[0] for e in events], ["register", "unregister", "close"])

    def test_mdns_graceful_fallback_when_zeroconf_missing(self):
        real_import = builtins.__import__

        def fake_import(name, *args, **kwargs):
            if name == "zeroconf":
                raise ImportError("No module named 'zeroconf'")
            return real_import(name, *args, **kwargs)

        adv = bb.MdnsAdvertiser(port=8080, hubs=["ev3"], host_ip="127.0.0.1")
        with mock.patch.object(builtins, "__import__", side_effect=fake_import):
            self.assertFalse(adv.start())
        self.assertFalse(adv.active)
        self.assertIn("zeroconf", adv.fallback_reason or "")


class TestCliAndLegacyShims(unittest.TestCase):
    """Verify unified CLI flags and backward-compatible legacy shims."""

    def test_list_hubs_exits_cleanly(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = bb.main(["--list-hubs"])
        self.assertEqual(rc, 0)
        out = buf.getvalue()
        self.assertIn("_brickwright._tcp.local.", out)
        for hub in ("ev3", "nxt", "rcx", "spike", "boost", "poweredup", "wedo2"):
            self.assertIn(hub, out)

    def test_legacy_shims_map_defaults_and_forward_flags(self):
        parser = bb.build_arg_parser()

        # lego_bridge.py -> multi-port nxt/spike/boost
        cfg1 = bb.config_from_args(
            parser.parse_args(lego_bridge.build_shim_argv(["--no-mdns"]))
        )
        self.assertTrue(cfg1.multi_port)
        self.assertEqual(
            cfg1.hubs, [bb.HubType.NXT, bb.HubType.SPIKE, bb.HubType.BOOST]
        )
        self.assertFalse(cfg1.mdns_enabled)

        # lego_bridge_unified.py -> multi-port nxt/spike/boost/ev3
        cfg2 = bb.config_from_args(
            parser.parse_args(lego_bridge_unified.build_shim_argv([]))
        )
        self.assertTrue(cfg2.multi_port)
        self.assertEqual(
            cfg2.hubs,
            [bb.HubType.NXT, bb.HubType.SPIKE, bb.HubType.BOOST, bb.HubType.EV3],
        )

        # universal_bridge.py -> Scratch Link mode on 20110, supports --no-ssl & --port
        cfg3 = bb.config_from_args(
            parser.parse_args(
                universal_bridge.build_shim_argv(["--no-ssl", "--port", "20111"])
            )
        )
        self.assertEqual(cfg3.mode, "scratchlink")
        self.assertEqual(cfg3.port, 20111)
        self.assertFalse(cfg3.use_ssl)

        # universal_lego_bridge.py -> preserves --protocol-mode, --device-filter, etc.
        cfg4 = bb.config_from_args(
            parser.parse_args(
                universal_lego_bridge.build_shim_argv(
                    [
                        "--protocol-mode",
                        "normalized",
                        "--device-filter",
                        "nxt",
                        "ev3",
                        "--no-auto-reconnect",
                        "--no-hot-swap",
                    ]
                )
            )
        )
        self.assertEqual(cfg4.protocol_mode, "normalized")
        self.assertEqual(cfg4.hubs, [bb.HubType.NXT, bb.HubType.EV3])
        self.assertFalse(cfg4.auto_reconnect)
        self.assertFalse(cfg4.hot_swap)

    def test_hub_bridge_session_end_to_end(self):
        cfg = bb.BridgeConfig(queue_max_items=8, queue_max_bytes=1024)
        session = bb.HubBridgeSession(bb.HubType.EV3, cfg)
        frame = session.framer.encode(b"\x01\x00\x00\x00\x00\x99")
        accepted = session.handle_client_bytes(frame[:3])
        self.assertEqual(accepted, [])
        accepted = session.handle_client_bytes(frame[3:])
        self.assertEqual(accepted, [frame])
        self.assertEqual(session.tx_queue.get_nowait(), frame)
        stats = session.snapshot_stats()
        self.assertEqual(stats["frames_ok"], 1)
        self.assertEqual(stats["tx_enqueued"], 1)


if __name__ == "__main__":
    unittest.main()
