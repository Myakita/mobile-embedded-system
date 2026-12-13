"""The pure parts of ci/stand_config.py: the requests it sends are the first vector of protocol/vectors/config with only
the version, id and the named change differing, and the topics follow protocol/spec/config-v1.md. No broker, no edge."""

import sys
import unittest
from pathlib import Path

CI_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(CI_DIR))
import stand_config as sc  # noqa: E402

ROOT = "mesh-a/7F10/21A0"
DEVICE = "0000000019AA0221"
CLIENT = "000000007A831204"


class StandConfigRequests(unittest.TestCase):
    def test_topics_swap_to_and_from(self):
        self.assertEqual(sc.request_topic(ROOT, DEVICE, CLIENT), f"{ROOT}/config/to/{DEVICE}/from/{CLIENT}")
        self.assertEqual(sc.reply_topic(ROOT, CLIENT, DEVICE), f"{ROOT}/config/to/{CLIENT}/from/{DEVICE}")

    def test_request_is_the_vector_with_a_new_version_and_id(self):
        base, request = sc.base_request(), sc.make_request(7)
        self.assertEqual(request["version"], 7)
        self.assertNotEqual(request["id"], base["id"])
        self.assertEqual({k: v for k, v in request.items() if k not in ("version", "id")},
                         {k: v for k, v in base.items() if k not in ("version", "id")})

    def test_named_changes_touch_one_field(self):
        self.assertEqual(sc.make_request(5, period=4)["config"]["sensors"]["period"], 4)
        self.assertEqual(sc.make_request(5, sender="0000000000000001")["from"], "0000000000000001")
        self.assertEqual(sc.make_request(5)["config"], sc.base_request()["config"])

    def test_ids_differ_per_version(self):
        self.assertNotEqual(sc.make_request(4)["id"], sc.make_request(5)["id"])


if __name__ == "__main__":
    unittest.main()
