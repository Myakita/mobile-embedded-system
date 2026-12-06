import unittest

import stand


class ParseReceived(unittest.TestCase):
    def test_three_fields_are_topic_qos_and_payload(self):
        self.assertEqual(stand.parse_received("t 1 ab"), ("t", "1", "ab"))

    def test_empty_line_is_skipped(self):
        self.assertIsNone(stand.parse_received(""))

    def test_two_fields_are_skipped(self):
        self.assertIsNone(stand.parse_received("a b"))

    def test_four_fields_are_skipped(self):
        self.assertIsNone(stand.parse_received("a b c d"))
