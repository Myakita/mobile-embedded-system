"""ci/accept_direct.py (R-10): reading the network key from provision.properties, the address the app is given, the
defaults of the arguments, the env file that moves BROKER_PORT, and the UART/log helpers that the device side uses.
Needs python `cryptography` (through stand_direct); without it the module is skipped.
"""

import contextlib
import importlib.util
import io
import sys
import tempfile
import unittest
from pathlib import Path

CI_DIR = Path(__file__).resolve().parent
HAVE_CRYPTO = importlib.util.find_spec("cryptography") is not None

if HAVE_CRYPTO:
    sys.path.insert(0, str(CI_DIR))
    import accept_direct as ad
    import framing

KEY_HEX = bytes(range(32)).hex()
KEY_HEX_16 = bytes(range(16)).hex()


def write_provision(directory: str, text: str) -> Path:
    path = Path(directory) / "provision.properties"
    path.write_text(text)
    return path


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class ProvisionKey(unittest.TestCase):
    def test_key_id_profile_and_key_come_from_the_file(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, f"keyId=7\nalgorithm=AES_256_GCM\nkeyHex={KEY_HEX}\n")
            self.assertEqual(ad.provision_key(path), (7, "AES-256-GCM", KEY_HEX))

    def test_missing_key_id_and_algorithm_fall_back_to_the_stand_values(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, f"keyHex={KEY_HEX}\n")
            self.assertEqual(ad.provision_key(path), (1, "AES-256-GCM", KEY_HEX))

    def test_chacha_algorithm_name_becomes_the_edge_profile(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, f"algorithm=ChaCha20_Poly1305\nkeyHex={KEY_HEX}\n")
            self.assertEqual(ad.provision_key(path)[1], "ChaCha20-Poly1305")

    def test_aes_128_takes_a_16_byte_key(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, f"algorithm=AES_128_GCM\nkeyHex={KEY_HEX_16}\n")
            self.assertEqual(ad.provision_key(path), (1, "AES-128-GCM", KEY_HEX_16))

    def test_missing_file_is_a_clear_exit(self):
        with tempfile.TemporaryDirectory() as directory, self.assertRaisesRegex(SystemExit, "нет файла"):
            ad.provision_key(Path(directory) / "provision.properties")

    def test_no_key_hex_is_a_clear_exit(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, "keyId=1\nalgorithm=AES_256_GCM\n")
            with self.assertRaisesRegex(SystemExit, "нет keyHex"):
                ad.provision_key(path)

    def test_key_length_must_match_the_algorithm(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, f"algorithm=AES_256_GCM\nkeyHex={KEY_HEX_16}\n")
            with self.assertRaisesRegex(SystemExit, "16 байт"):
                ad.provision_key(path)

    def test_key_id_must_be_a_number(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, f"keyId=one\nkeyHex={KEY_HEX}\n")
            with self.assertRaisesRegex(SystemExit, "keyId .* не число: one"):
                ad.provision_key(path)

    def test_key_hex_must_be_hex(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, "keyHex=" + "zz" * 32 + "\n")
            with self.assertRaisesRegex(SystemExit, "не hex"):
                ad.provision_key(path)

    def test_unknown_algorithm_is_a_clear_exit(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_provision(directory, f"algorithm=RSA_2048\nkeyHex={KEY_HEX}\n")
            with self.assertRaisesRegex(SystemExit, "algorithm RSA_2048"):
                ad.provision_key(path)


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class Arguments(unittest.TestCase):
    def test_defaults(self):
        args = ad.build_parser().parse_args(["build/rpi-app/edge", "--provision", "provision.properties"])
        self.assertEqual(args.port, 9100)
        self.assertEqual(args.bind, "0.0.0.0")
        self.assertEqual(args.interval, 3.0)
        self.assertEqual(args.sequence_state.parts[-3:], ("build", "accept-direct", "sequence"))

    def test_provision_is_required(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            ad.build_parser().parse_args(["build/rpi-app/edge"])

    def test_given_port_and_interval_replace_the_defaults(self):
        args = ad.build_parser().parse_args(["edge", "--provision", "p", "--port", "9201", "--interval", "0.5"])
        self.assertEqual((args.port, args.interval), (9201, 0.5))


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class AppAddress(unittest.TestCase):
    def test_the_app_is_given_the_emulator_host_and_the_port(self):
        self.assertEqual(ad.app_address(9100), "10.0.2.2:9100")
        self.assertEqual(ad.app_address(9201), "10.0.2.2:9201")


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class ClosedStandEnv(unittest.TestCase):
    def test_only_the_broker_port_is_moved_after_stand_env(self):
        text = ad.closed_stand_env(Path("/x/stand.env"), 45123)
        self.assertEqual(text, '. "/x/stand.env"\nBROKER_PORT=45123\n')


@unittest.skipUnless(HAVE_CRYPTO, "python cryptography is not installed")
class DeviceSide(unittest.TestCase):
    def test_complete_lines_wait_for_the_newline(self):
        self.assertEqual(ad.complete_lines("a\nb\nc", 0), (["a", "b"], 4))
        self.assertEqual(ad.complete_lines("a\nb\nc\n", 4), (["c"], 6))
        self.assertEqual(ad.complete_lines("a\nb", 2), ([], 2))

    def test_take_orders_returns_each_order_and_keeps_the_unfinished_frame(self):
        first, second = bytes([1]) * 54, bytes([2]) * 54
        stream = framing.uart_frame(first) + framing.uart_frame(second) + b"\xa5"
        self.assertEqual(ad.take_orders(stream), ([first, second], b"\xa5"))


if __name__ == "__main__":
    unittest.main()
