"""ci/accept_inject.py builds the frames of the manual acceptance run (R-06, R-09): the good frame opens under the
network key with the values R-06 expects, the wrong-key and bad-tag ones must not open, and sequence/time are fresh.
Needs python `cryptography` (in the ubuntu image of `make docker-check`); without it the module is skipped.
"""

import argparse
import importlib.util
import struct
import sys
import unittest
from pathlib import Path
from unittest import mock

CI_DIR = Path(__file__).resolve().parent
HAVE_CRYPTO = importlib.util.find_spec("cryptography") is not None

if HAVE_CRYPTO:
    sys.path.insert(0, str(CI_DIR))
    import accept_inject as ai
    from envelope_v1 import EnvelopeError, open_envelope, topic_tail

KEY = bytes(range(32))
KEYS = {1: ("AES-256-GCM", KEY)}
ROOT = "mesh-a/7F10/21A0"
TEMPERATURE_AT = 37  # int16 LE right after destinationId (lmash-v1: header 37 bytes)
SEQUENCE_AT = 5  # uint32 LE (protocol/spec/lmash-v1.md, header table)
TIMESTAMP_AT = 9  # uint32 LE, Unix seconds
DEVICE_SERIAL_AT = 13  # uint64 LE


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class AcceptInject(unittest.TestCase):
    def setUp(self):
        self.frame, self.serial, self.destination = ai.build_frame(1002, 4242)
        self.topic = f"{ROOT}/telemetry/to/{self.destination:016X}/from/{self.serial:016X}"

    def payload(self, kind):
        return ai.payload_for(kind, self.frame, self.topic, 1, KEY)

    def test_good_opens_and_carries_r06_values(self):
        opened = open_envelope(KEYS, self.payload("good"), topic_tail(self.topic))
        self.assertEqual(opened, self.frame)
        self.assertEqual(struct.unpack_from("<h", opened, TEMPERATURE_AT)[0], 3672)  # 36.72 C

    def test_wrong_key_and_bad_tag_do_not_open(self):
        for kind in ("wrong-key", "bad-tag"):
            with self.subTest(kind=kind), self.assertRaises(EnvelopeError):
                open_envelope(KEYS, self.payload(kind), topic_tail(self.topic))

    def test_wrong_key_is_unknown_key_to_the_network_key(self):
        with self.assertRaises(EnvelopeError) as ctx:
            open_envelope(KEYS, self.payload("wrong-key"), topic_tail(self.topic))
        self.assertEqual(ctx.exception.code, "UNKNOWN_KEY")

    def test_bad_tag_is_authentication_failure_and_only_the_tag_is_damaged(self):
        damaged = self.payload("bad-tag")
        with self.assertRaises(EnvelopeError) as ctx:
            open_envelope(KEYS, damaged, topic_tail(self.topic))
        self.assertEqual(ctx.exception.code, "AUTHENTICATION_FAILED")
        repaired = damaged[:-1] + bytes([damaged[-1] ^ 0x01])
        self.assertEqual(open_envelope(KEYS, repaired, topic_tail(self.topic)), self.frame)

    def test_plain_is_the_bare_54_bytes(self):
        self.assertEqual(self.payload("plain"), self.frame)
        self.assertEqual(len(self.frame), 54)

    def test_sequence_and_timestamp_are_fresh(self):
        with mock.patch.object(ai.time, "time", return_value=1767225600.0):
            frame, _, _ = ai.build_frame(1002, 4242)
        (sequence,) = struct.unpack_from("<I", frame, SEQUENCE_AT)
        (timestamp,) = struct.unpack_from("<I", frame, TIMESTAMP_AT)
        self.assertEqual(sequence, 4242)
        self.assertEqual(timestamp, 1767225600)

    def test_device_serial_override_changes_topic_source(self):
        frame, serial, _ = ai.build_frame(1002, 1, 99881101)
        self.assertEqual(serial, 99881101)
        (in_frame,) = struct.unpack_from("<Q", frame, DEVICE_SERIAL_AT)
        self.assertEqual(in_frame, 99881101)

    def test_wrong_key_carries_another_key_id(self):
        (key_id,) = struct.unpack_from("<Q", self.payload("wrong-key"), 1)
        self.assertEqual(key_id, 2)

    def test_bad_tag_keeps_the_key_id(self):
        (key_id,) = struct.unpack_from("<Q", self.payload("bad-tag"), 1)
        self.assertEqual(key_id, 1)

    def test_check_in_response_opens_under_network_key_with_flag_0x80(self):
        with mock.patch.object(ai.time, "time", return_value=1767225600.0):
            plain, _, _ = ai.build_frame(1002, 4242)
            answer, _, _ = ai.build_frame(1002, 4242, None, ai.lmash_v1.FLAG_CHECK_IN_RESPONSE)
        payload = ai.payload_for("check-in-response", answer, self.topic, 1, KEY)
        opened = open_envelope(KEYS, payload, topic_tail(self.topic))
        self.assertEqual(opened[3], 0x80)
        self.assertEqual(opened[:3] + opened[4:], plain[:3] + plain[4:])


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class PublishCommand(unittest.TestCase):
    def args(self, **extra):
        base = dict(host="127.0.0.1", port=8883, ca="/x/ca.crt", mqtt_user=None, mqtt_password=None)
        return argparse.Namespace(**dict(base, **extra))

    def test_anonymous_broker_gets_no_login(self):
        command = ai.publish_command(self.args(), "a/b")
        self.assertNotIn("-u", command)
        self.assertNotIn("-P", command)

    def test_login_is_passed_to_mosquitto_pub(self):
        command = ai.publish_command(self.args(mqtt_user="edge", mqtt_password="pw"), "a/b")
        self.assertEqual(command[command.index("-u") + 1], "edge")
        self.assertEqual(command[command.index("-P") + 1], "pw")
        self.assertEqual(command[command.index("-t") + 1], "a/b")


if __name__ == "__main__":
    unittest.main()
