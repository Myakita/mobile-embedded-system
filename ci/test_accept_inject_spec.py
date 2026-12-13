"""ci/accept_inject.py builds the frames of the manual acceptance run (R-06, R-09): the good frame opens under the
network key with the values R-06 expects, the wrong-key and bad-tag ones must not open, and sequence/time are fresh.
Needs python `cryptography` (in the ubuntu image of `make docker-check`); without it the module is skipped.
"""

import importlib.util
import struct
import sys
import unittest
from pathlib import Path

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

    def test_plain_is_the_bare_54_bytes(self):
        self.assertEqual(self.payload("plain"), self.frame)
        self.assertEqual(len(self.frame), 54)

    def test_device_serial_override_changes_topic_source(self):
        _, serial, _ = ai.build_frame(1002, 1, 99881101)
        self.assertEqual(serial, 99881101)


if __name__ == "__main__":
    unittest.main()
