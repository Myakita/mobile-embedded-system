import struct
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

import demo

DEVICES = "List of devices attached\n{}\n\n"


class PickEmulator(unittest.TestCase):
    def test_takes_the_emulator_not_the_phone(self):
        listing = DEVICES.format("R58M12345\tdevice\nemulator-5554\tdevice")
        self.assertEqual(demo.pick_emulator(listing), "emulator-5554")

    def test_never_a_phone(self):
        self.assertIsNone(demo.pick_emulator(DEVICES.format("R58M12345\tdevice")))

    def test_skips_an_emulator_that_is_not_ready(self):
        listing = DEVICES.format("emulator-5554\toffline\nemulator-5556\tunauthorized")
        self.assertIsNone(demo.pick_emulator(listing))


class ChooseEdge(unittest.TestCase):
    def test_order_is_qemu_host_broker(self):
        self.assertEqual(demo.choose_edge(None, True, True), "qemu")
        self.assertEqual(demo.choose_edge(None, False, True), "host")
        self.assertEqual(demo.choose_edge(None, False, False), "broker")

    def test_forced_mode_wins(self):
        self.assertEqual(demo.choose_edge("broker", True, True), "broker")


class FrameSequence(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.state = Path(tmp.name) / "demo" / "sequence.state"

    def stub(self):
        # make_frame reads only demo.sequence_store; a stub with that attribute starts no stand.
        return SimpleNamespace(sequence_store=demo.sequence_store.SequenceStore(self.state))

    def test_consecutive_frames_carry_consecutive_sequence(self):
        stub = self.stub()
        wire1, seq1 = demo.make_frame(stub, {})
        wire2, seq2 = demo.make_frame(stub, {})
        self.assertEqual(seq1, 1)
        self.assertEqual(seq2, seq1 + 1)
        self.assertEqual(struct.unpack_from("<I", wire1, 5)[0], seq1)
        self.assertEqual(struct.unpack_from("<I", wire2, 5)[0], seq2)

    def test_new_store_on_same_file_continues_after_restart(self):
        stub = self.stub()
        demo.make_frame(stub, {})
        _, seq2 = demo.make_frame(stub, {})
        wire3, seq3 = demo.make_frame(self.stub(), {})
        self.assertEqual(seq3, seq2 + 1)
        self.assertEqual(struct.unpack_from("<I", wire3, 5)[0], seq3)


if __name__ == "__main__":
    unittest.main()


class InjectCommand(unittest.TestCase):
    ENV = {"EDGE_USER": "edge", "EDGE_PASS": "edge-pw"}

    def test_names_the_files_and_the_login_of_this_demo(self):
        broker = SimpleNamespace(app_dir=Path("/tmp/mes-demo-x/app"))
        command = demo.inject_command(SimpleNamespace(broker=broker, android=object(), env=self.ENV))
        self.assertIn("--provision /tmp/mes-demo-x/app/provision.properties", command)
        self.assertIn("--ca /tmp/mes-demo-x/app/ca.crt", command)
        self.assertIn("--mqtt-user edge --mqtt-password edge-pw", command)

    def test_no_command_without_the_app(self):
        broker = SimpleNamespace(app_dir=Path("/tmp/x/app"))
        self.assertIsNone(demo.inject_command(SimpleNamespace(broker=broker, android=None, env=self.ENV)))

    def test_no_command_when_the_stand_wrote_no_app_files(self):
        self.assertIsNone(demo.inject_command(SimpleNamespace(broker=SimpleNamespace(), android=object(), env=self.ENV)))
