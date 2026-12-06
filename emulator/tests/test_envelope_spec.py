"""Specification tests for emulator/envelope_v1.py (AEAD envelope, contract K-2).

Reference: protocol/spec/envelope-v1.md, protocol/vectors/envelope/aead-v1.json,
protocol/vectors/telemetry-v1.json. Expectations come from the vector files only.
"""

import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "emulator"))

from envelope_v1 import IV_SIZE, EnvelopeError, open_envelope, seal

VECTORS = ROOT / "protocol" / "vectors"
AEAD_VECTORS = VECTORS / "envelope" / "aead-v1.json"
TELEMETRY_VECTOR = VECTORS / "telemetry-v1.json"
SEALED_LMASH_SIZE = 92
IV_OFFSET = 10


def load_aead_vectors():
    vectors = json.loads(AEAD_VECTORS.read_text(encoding="utf-8"))
    if not vectors:
        raise AssertionError("no AEAD vectors found")
    return vectors


def keys_for(vector):
    return {vector["keyId"]: (vector["profile"], bytes.fromhex(vector["keyHex"]))}


class AeadVectors(unittest.TestCase):
    def test_vectors_open_and_seal(self):
        for vector in load_aead_vectors():
            with self.subTest(vector=vector["name"]):
                envelope = bytes.fromhex(vector["envelopeHex"])
                keys = keys_for(vector)
                if "error" in vector:
                    with self.assertRaises(EnvelopeError) as raised:
                        open_envelope(keys, envelope)
                    self.assertEqual(raised.exception.code, vector["error"])
                    continue
                plaintext = bytes.fromhex(vector["plaintextHex"])
                self.assertEqual(open_envelope(keys, envelope), plaintext)
                iv = envelope[IV_OFFSET:IV_OFFSET + IV_SIZE]
                sealed = seal(vector["keyId"], vector["profile"],
                              bytes.fromhex(vector["keyHex"]), iv, plaintext)
                self.assertEqual(sealed.hex(), vector["envelopeHex"])


class TelemetryRoundTrip(unittest.TestCase):
    def test_telemetry_seals_to_92_bytes_and_opens_back(self):
        record = next(v for v in load_aead_vectors() if v["name"] == "ok-aes-128-gcm")
        telemetry = json.loads(TELEMETRY_VECTOR.read_text(encoding="utf-8"))
        plaintext = bytes.fromhex(telemetry["wireHex"])
        key = bytes.fromhex(record["keyHex"])
        iv = bytes.fromhex(record["envelopeHex"])[IV_OFFSET:IV_OFFSET + IV_SIZE]
        sealed = seal(record["keyId"], record["profile"], key, iv, plaintext)
        self.assertEqual(len(sealed), SEALED_LMASH_SIZE)
        keys = {record["keyId"]: (record["profile"], key)}
        self.assertEqual(open_envelope(keys, sealed), plaintext)


if __name__ == "__main__":
    unittest.main()
