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

from envelope_v1 import IV_SIZE, EnvelopeError, open_envelope, seal, seal_aad, topic_tail

VECTORS = ROOT / "protocol" / "vectors"
AEAD_VECTORS = VECTORS / "envelope" / "aead-v1.json"
AAD_VECTORS = VECTORS / "envelope" / "aead-aad-v1.json"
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


def load_aad_vectors():
    vectors = json.loads(AAD_VECTORS.read_text(encoding="utf-8"))
    if not vectors:
        raise AssertionError("no AAD vectors found")
    return vectors


class AadVectors(unittest.TestCase):
    """aead-aad-v1.json: flag 0x03, AAD = envelope bytes 0..9 + the topic tail."""

    def test_vectors_open_and_seal(self):
        vectors = load_aad_vectors()
        self.assertEqual(len(vectors), 7)
        for vector in vectors:
            with self.subTest(vector=vector["name"]):
                envelope = bytes.fromhex(vector["envelopeHex"])
                keys = keys_for(vector)
                if "error" in vector:
                    with self.assertRaises(EnvelopeError) as raised:
                        open_envelope(keys, envelope, vector["topicTail"])
                    self.assertEqual(raised.exception.code, vector["error"])
                    continue
                plaintext = bytes.fromhex(vector["plaintextHex"])
                self.assertEqual(open_envelope(keys, envelope, vector["topicTail"]), plaintext)
                iv = envelope[IV_OFFSET:IV_OFFSET + IV_SIZE]
                sealed = seal_aad(vector["keyId"], vector["profile"], bytes.fromhex(vector["keyHex"]),
                                  iv, plaintext, vector["topicTail"])
                self.assertEqual(sealed.hex(), vector["envelopeHex"])

    def test_good_vectors_do_not_open_without_the_tail(self):
        for vector in load_aad_vectors():
            if "error" in vector:
                continue
            with self.subTest(vector=vector["name"]):
                with self.assertRaises(EnvelopeError) as raised:
                    open_envelope(keys_for(vector), bytes.fromhex(vector["envelopeHex"]))
                self.assertEqual(raised.exception.code, "AUTHENTICATION_FAILED")

    def test_flag_one_ignores_the_tail(self):
        for vector in load_aead_vectors():
            if "error" in vector:
                continue
            with self.subTest(vector=vector["name"]):
                envelope = bytes.fromhex(vector["envelopeHex"])
                plaintext = bytes.fromhex(vector["plaintextHex"])
                keys = keys_for(vector)
                other = "command/to/0000000000000001/from/0000000000000002"
                self.assertEqual(open_envelope(keys, envelope, other), plaintext)

    def test_unknown_flags_are_refused_at_step_zero(self):
        vector = next(v for v in load_aad_vectors() if v["name"] == "ok-aad-aes-128-gcm")
        envelope = bytearray.fromhex(vector["envelopeHex"])
        for flag in (0x00, 0x02, 0x05, 0x80, 0xFF):
            envelope[0] = flag
            with self.subTest(flag=flag):
                with self.assertRaises(EnvelopeError) as raised:
                    open_envelope(keys_for(vector), bytes(envelope), vector["topicTail"])
                self.assertEqual(raised.exception.code, "DECRYPTION_FAILED")

    def test_seal_with_explicit_aad_defaults_to_empty(self):
        vector = next(v for v in load_aead_vectors() if v["name"] == "ok-aes-128-gcm")
        key, iv = bytes.fromhex(vector["keyHex"]), bytes(range(IV_SIZE))
        plain = bytes.fromhex(vector["plaintextHex"])
        plain_seal = seal(1, "AES-128-GCM", key, iv, plain)
        self.assertEqual(plain_seal, seal(1, "AES-128-GCM", key, iv, plain, aad=None))
        extra = seal(1, "AES-128-GCM", key, iv, plain, aad=b"x")
        self.assertNotEqual(plain_seal, extra)
        with self.assertRaises(EnvelopeError) as raised:
            open_envelope(keys_for(vector), extra)
        self.assertEqual(raised.exception.code, "AUTHENTICATION_FAILED")


class TopicTail(unittest.TestCase):
    TAIL = "command/to/000000007A831204/from/00000000000003E9"

    def test_last_five_levels(self):
        self.assertEqual(topic_tail("mesh-a/7F10/21A0/" + self.TAIL), self.TAIL)
        self.assertEqual(topic_tail(self.TAIL), self.TAIL)
        self.assertEqual(topic_tail("x/telemetry/to/1/from/2"), "telemetry/to/1/from/2")

    def test_other_shapes_have_no_tail(self):
        for topic in ("", "command", "to/1/from/2", "command/at/1/from/2", "command/to/1/by/2",
                      "command/to//from/2", "command/to/1/from/", "/to/1/from/2"):
            with self.subTest(topic=topic):
                self.assertEqual(topic_tail(topic), "")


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
