"""Specification test for emulator/ip_paths.py (K-8: two IP paths, one MQTT session).

Reference: protocol/vectors/ip-paths/ip-paths-v1.json.
"""

import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "emulator"))

from ip_paths import select

VECTORS = ROOT / "protocol" / "vectors" / "ip-paths"


class IpPathVectors(unittest.TestCase):
    def test_vectors_select_expected_path(self):
        files = sorted(VECTORS.glob("*.json"))
        self.assertTrue(files, "no ip-paths vectors found")
        for file in files:
            for vector in json.loads(file.read_text(encoding="utf-8")):
                with self.subTest(vector=vector["name"]):
                    events = [tuple(event) for event in vector["events"]]
                    self.assertEqual(select(vector["paths"], events), vector["selected"])


if __name__ == "__main__":
    unittest.main()
