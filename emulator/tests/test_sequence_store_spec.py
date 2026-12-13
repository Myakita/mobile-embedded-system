"""Contract tests for the file-backed sequence store (protocol/spec/lmash-v1.md, "Номер sequence").

Each test gets its own temporary directory, so no state is shared between tests.
"""

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "emulator"))

from lmash_v1 import ProtocolError
from sequence_store import SequenceStore


class SequenceStoreSpec(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.state = Path(self._tmp.name) / "state" / "sequence.txt"

    def test_first_value_is_one(self):
        self.assertEqual(SequenceStore(self.state).next(), 1)

    def test_three_calls_give_one_two_three(self):
        store = SequenceStore(self.state)
        self.assertEqual([store.next(), store.next(), store.next()], [1, 2, 3])

    def test_new_object_on_same_file_continues(self):
        store = SequenceStore(self.state)
        for _ in range(3):
            store.next()
        self.assertEqual(SequenceStore(self.state).next(), 4)

    def test_garbage_file_raises_and_is_not_overwritten(self):
        self.state.parent.mkdir(parents=True)
        self.state.write_text("not a number", encoding="utf-8")
        with self.assertRaises(ProtocolError) as ctx:
            SequenceStore(self.state).next()
        self.assertEqual(str(ctx.exception), "SEQUENCE_STORE_ERROR")
        self.assertEqual(self.state.read_text(encoding="utf-8"), "not a number")

    def test_exhausted_file_raises_sequence_exhausted(self):
        self.state.parent.mkdir(parents=True)
        self.state.write_text("4294967295\n", encoding="utf-8")
        with self.assertRaises(ProtocolError) as ctx:
            SequenceStore(self.state).next()
        self.assertEqual(str(ctx.exception), "SEQUENCE_EXHAUSTED")
        self.assertEqual(self.state.read_text(encoding="utf-8"), "4294967295\n")

    def test_unreadable_number_raises_and_file_is_kept(self):
        self.state.parent.mkdir(parents=True)
        for text in ("", "-1", "4294967296", "not a number"):
            with self.subTest(text=text):
                self.state.write_text(text, encoding="utf-8")
                with self.assertRaises(ProtocolError) as ctx:
                    SequenceStore(self.state).next()
                self.assertEqual(str(ctx.exception), "SEQUENCE_STORE_ERROR")
                self.assertEqual(self.state.read_text(encoding="utf-8"), text)

    def test_state_path_is_a_directory_raises_store_error(self):
        self.state.mkdir(parents=True)
        with self.assertRaises(ProtocolError) as ctx:
            SequenceStore(self.state).next()
        self.assertEqual(str(ctx.exception), "SEQUENCE_STORE_ERROR")
        self.assertTrue(self.state.is_dir())

    def test_parent_that_is_a_file_raises_instead_of_returning_a_number(self):
        self.state.parent.write_text("blocker\n", encoding="utf-8")
        with self.assertRaises(ProtocolError) as ctx:
            SequenceStore(self.state).next()
        self.assertEqual(str(ctx.exception), "SEQUENCE_STORE_ERROR")
        self.assertEqual(self.state.parent.read_text(encoding="utf-8"), "blocker\n")

    def test_no_temporary_file_is_left_after_success(self):
        store = SequenceStore(self.state)
        store.next()
        store.next()
        self.assertEqual(sorted(p.name for p in self.state.parent.iterdir()), ["sequence.txt"])

    def test_last_value_is_issued_once_then_exhausted(self):
        self.state.parent.mkdir(parents=True)
        self.state.write_text("4294967294\n", encoding="utf-8")
        self.assertEqual(SequenceStore(self.state).next(), 4294967295)
        self.assertEqual(self.state.read_text(encoding="utf-8"), "4294967295\n")
        with self.assertRaises(ProtocolError) as ctx:
            SequenceStore(self.state).next()
        self.assertEqual(str(ctx.exception), "SEQUENCE_EXHAUSTED")


if __name__ == "__main__":
    unittest.main()
