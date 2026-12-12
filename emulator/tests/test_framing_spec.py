"""Specification tests for emulator/framing.py (UART framing K-1, direct channel K-5).

Reference: protocol/spec/uart-framing-v1.md, protocol/spec/direct-v1.md,
protocol/vectors/uart/uart-framing-v1.json, protocol/vectors/direct/direct-v1.json.
Expectations come from the vector files; the only literal is the CRC check value.
"""

import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "emulator"))

from framing import crc16, direct_deframe, direct_frame, uart_deframe, uart_frame, uart_take

VECTORS = ROOT / "protocol" / "vectors"


def load(folder, name):
    path = VECTORS / folder / name
    return json.loads(path.read_text(encoding="utf-8"))


class Crc16(unittest.TestCase):
    def test_check_value(self):
        self.assertEqual(crc16(b"123456789"), 0x29B1)


class UartVectors(unittest.TestCase):
    def test_deframe_matches_vectors(self):
        vectors = load("uart", "uart-framing-v1.json")
        self.assertTrue(vectors, "no uart framing vectors found")
        for vector in vectors:
            with self.subTest(vector=vector["name"]):
                result = uart_deframe(bytes.fromhex(vector["streamHex"]))
                self.assertEqual([p.hex() for p in result["payloads"]], vector["payloadsHex"])
                self.assertEqual(result["badCrc"], vector["badCrc"])
                self.assertEqual(result["badLength"], vector["badLength"])
                self.assertEqual(result["discardedBytes"], vector["discardedBytes"])
                self.assertEqual(result["pendingBytes"], vector["pendingBytes"])

    def test_clean_streams_encode_back_byte_for_byte(self):
        vectors = load("uart", "uart-framing-v1.json")
        clean = [
            v for v in vectors
            if v["badCrc"] == 0 and v["badLength"] == 0
            and v["discardedBytes"] == 0 and v["pendingBytes"] == 0
        ]
        self.assertTrue(clean, "no clean uart vectors found")
        for vector in clean:
            with self.subTest(vector=vector["name"]):
                wire = b"".join(uart_frame(bytes.fromhex(p)) for p in vector["payloadsHex"])
                self.assertEqual(wire.hex(), vector["streamHex"])


class UartTake(unittest.TestCase):
    """uart_take hands out one frame at a time: the same payloads and leftover as uart_deframe."""

    def take_all(self, stream):
        payloads = []
        while True:
            payload, stream = uart_take(stream)
            if payload is None:
                return payloads, stream
            payloads.append(payload)

    def test_vectors_give_the_same_payloads_and_pending_bytes(self):
        vectors = load("uart", "uart-framing-v1.json")
        self.assertTrue(vectors, "no uart framing vectors found")
        for vector in vectors:
            with self.subTest(vector=vector["name"]):
                payloads, rest = self.take_all(bytes.fromhex(vector["streamHex"]))
                self.assertEqual([p.hex() for p in payloads], vector["payloadsHex"])
                self.assertEqual(len(rest), vector["pendingBytes"])

    def test_frame_split_over_chunks_is_completed_by_the_next_one(self):
        frame = uart_frame(bytes(range(54)))
        for cut in (1, 2, 3, 30, 58):
            with self.subTest(cut=cut):
                payload, rest = uart_take(frame[:cut])
                self.assertIsNone(payload)
                self.assertEqual(rest, frame[:cut])
                payload, rest = uart_take(rest + frame[cut:])
                self.assertEqual(payload, bytes(range(54)))
                self.assertEqual(rest, b"")

    def test_bytes_after_the_frame_are_kept(self):
        frame = uart_frame(bytes(54))
        payload, rest = uart_take(frame + b"\x01" + frame[:10])
        self.assertEqual(payload, bytes(54))
        self.assertEqual(rest, b"\x01" + frame[:10])

    def test_empty_and_garbage_streams_have_no_frame(self):
        self.assertEqual(uart_take(b""), (None, b""))
        self.assertEqual(uart_take(b"\x00\x01\x02"), (None, b""))


class DirectVectors(unittest.TestCase):
    def test_deframe_matches_vectors(self):
        vectors = load("direct", "direct-v1.json")
        self.assertTrue(vectors, "no direct framing vectors found")
        for vector in vectors:
            with self.subTest(vector=vector["name"]):
                result = direct_deframe(bytes.fromhex(vector["streamHex"]))
                self.assertEqual([m.hex() for m in result["messages"]], vector["messagesHex"])
                self.assertEqual(result["error"], vector["error"])
                self.assertEqual(result["pendingBytes"], vector["pendingBytes"])

    def test_clean_streams_encode_back_byte_for_byte(self):
        vectors = load("direct", "direct-v1.json")
        clean = [v for v in vectors if v["error"] is None and v["pendingBytes"] == 0]
        self.assertTrue(clean, "no clean direct vectors found")
        for vector in clean:
            with self.subTest(vector=vector["name"]):
                wire = b"".join(direct_frame(bytes.fromhex(m)) for m in vector["messagesHex"])
                self.assertEqual(wire.hex(), vector["streamHex"])


if __name__ == "__main__":
    unittest.main()
