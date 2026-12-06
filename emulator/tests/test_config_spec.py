"""Contract tests for emulator/config_v1.py (config message, K-4).

Reference: protocol/spec/config-v1.md, protocol/vectors/config/*.json.
Expectations come only from the vector files, nothing is written by hand here.
"""

import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "emulator"))

from config_v1 import apply

VECTORS = ROOT / "protocol" / "vectors" / "config"


def wire_bytes(case: dict) -> bytes:
    if "requestText" in case:
        return case["requestText"].encode("utf-8")
    return json.dumps(case["request"], separators=(",", ":"), ensure_ascii=False).encode("utf-8")


class ConfigVectors(unittest.TestCase):
    def cases(self):
        files = sorted(VECTORS.glob("*.json"))
        self.assertTrue(files, "no config vectors found")
        result = []
        for path in files:
            result.extend(json.loads(path.read_text(encoding="utf-8")))
        self.assertTrue(result, "config vectors are empty")
        return result

    def test_reply_and_applied_version_match_vectors(self):
        for case in self.cases():
            with self.subTest(vector=case["name"]):
                reply, state = apply(case["state"], wire_bytes(case))
                self.assertEqual(reply, case["reply"])
                self.assertEqual(state["appliedVersion"], case["appliedVersionAfter"])


if __name__ == "__main__":
    unittest.main()
