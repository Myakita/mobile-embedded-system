"""Contract tests for LMash v1 error classes and sequence rules (protocol K-6).

Reference: protocol/spec/lmash-v1.md, protocol/vectors/lmash-errors/*.json,
protocol/vectors/sequence/sequence-v1.json, protocol/vectors/*.json (root LMash vectors).
"""

import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "emulator"))

from lmash_v1 import ProtocolError, next_sequence, wire_error

VECTORS = ROOT / "protocol" / "vectors"


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


class WireErrorVectors(unittest.TestCase):
    def test_error_vectors_give_their_class(self):
        files = sorted((VECTORS / "lmash-errors").glob("*.json"))
        self.assertTrue(files, "no lmash-errors vectors found")
        self.assertGreaterEqual(len(files), 5)
        for path in files:
            doc = load(path)
            with self.subTest(vector=path.name):
                self.assertEqual(wire_error(bytes.fromhex(doc["wireHex"])), doc["error"])

    def test_root_vectors_pass_wire_checks(self):
        files = sorted(VECTORS.glob("*.json"))
        self.assertTrue(files, "no protocol vectors found")
        for path in files:
            doc = load(path)
            with self.subTest(vector=path.name):
                self.assertIsNone(wire_error(bytes.fromhex(doc["wireHex"])))


class SequenceVectors(unittest.TestCase):
    def test_sequence_vectors(self):
        cases = load(VECTORS / "sequence" / "sequence-v1.json")
        self.assertTrue(cases, "no sequence cases found")
        for case in cases:
            with self.subTest(vector=case["name"]):
                if "error" in case:
                    with self.assertRaises(ProtocolError) as ctx:
                        next_sequence(case["stored"])
                    self.assertEqual(str(ctx.exception), case["error"])
                else:
                    self.assertEqual(next_sequence(case["stored"]), case["next"])


if __name__ == "__main__":
    unittest.main()
