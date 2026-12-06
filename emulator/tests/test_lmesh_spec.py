"""Specification tests for emulator/lmesh_v1.py (LMesh v1 header, 41 bytes, little-endian).

Reference: protocol/spec/lmesh-v1.md (contract K-7), protocol/vectors/lmesh/*.json.
Equivalence classes: packets (encode/decode), errors (decode), receive results.
"""

import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "emulator"))

from lmesh_v1 import LMeshError, decode, encode, receive

LMESH_VECTORS = ROOT / "protocol" / "vectors" / "lmesh"


def load_vectors():
    files = sorted(LMESH_VECTORS.glob("*.json"))
    if not files:
        raise AssertionError("no lmesh vectors found")
    return [json.loads(p.read_text(encoding="utf-8")) for p in files]


class LMeshSpec(unittest.TestCase):
    def test_packets_encode_byte_for_byte(self):
        for doc in load_vectors():
            for vector in doc["packets"]:
                with self.subTest(vector=vector["name"]):
                    self.assertEqual(encode(vector["fields"]).hex(), vector["packetHex"])

    def test_packets_decode_to_fields(self):
        for doc in load_vectors():
            for vector in doc["packets"]:
                with self.subTest(vector=vector["name"]):
                    self.assertEqual(decode(bytes.fromhex(vector["packetHex"])), vector["fields"])

    def test_errors_decode_to_class(self):
        for doc in load_vectors():
            for vector in doc["errors"]:
                with self.subTest(vector=vector["name"]):
                    with self.assertRaises(LMeshError) as caught:
                        decode(bytes.fromhex(vector["packetHex"]))
                    self.assertEqual(caught.exception.code, vector["error"])

    def test_receive_results(self):
        for doc in load_vectors():
            for vector in doc["receive"]:
                with self.subTest(vector=vector["name"]):
                    seen = {tuple(pair) for pair in vector["seen"]}
                    out = receive(
                        vector["node"],
                        vector["neighbors"],
                        seen,
                        bytes.fromhex(vector["packetHex"]),
                    )
                    self.assertEqual(out["result"], vector["result"])
                    ack_hex = None if out["ack"] is None else out["ack"].hex()
                    self.assertEqual(ack_hex, vector["ackHex"])
                    self.assertEqual([frame.hex() for frame in out["forward"]], vector["forwardHex"])


if __name__ == "__main__":
    unittest.main()
