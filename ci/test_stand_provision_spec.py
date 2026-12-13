"""Unit tests for the app's stand provisioning: emulator/stand/lib.sh `stand_provision_conf` (the
provision.properties the debug build's StandProvisioner reads) and its wiring in ci/stand.py.

Stdlib only: bash and python3 run lib.sh on a sample stand.env (STAND_ENV); no adb, no mosquitto, no emulator.
The key set below is the contract with mobile_app's StandProvisioner.parse: renaming a key on one side only
fails here instead of at the first Android run.
"""

import importlib.util
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

CI_DIR = Path(__file__).resolve().parent
REPO = CI_DIR.parent
LIB = REPO / "emulator" / "stand" / "lib.sh"

# What StandProvisioner.parse reads; hierarchyPath may be empty but the line is always written.
PROVISION_KEYS = {"role", "networkId", "userId", "serial", "root", "hierarchyPath", "keyId", "algorithm",
                  "keyHex", "brokerHost", "brokerPort", "binding"}


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


stand = load_module("stand_under_test_provision", CI_DIR / "stand.py")

SAMPLE_ENV = """# sample, not the real stand.env
BROKER_PORT=9001
TOPIC_ROOT=mesh-b/AA01/BB02/CC03
EDGE_SERIAL=00000000000007D1
EDGE_DESTINATION=00000000000003E8
"""


def parse_properties(text):
    return dict(line.partition("=")[::2] for line in text.splitlines() if line)


class ProvisionConf(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.out = self.dir / "provision.properties"

    def generate(self, env_text=SAMPLE_ENV, extra=None, host="10.0.2.2", env_file=None):
        """Runs stand_provision_conf under STAND_ENV=<sample>; returns the CompletedProcess."""
        if env_file is None:
            env_file = self.dir / "stand.env"
            env_file.write_text(env_text)
        env = {"PATH": os.environ["PATH"], "STAND_ENV": str(env_file), **(extra or {})}
        script = f'set -euo pipefail; . "{LIB}"; stand_provision_conf "{self.out}" {host}'
        return subprocess.run(["bash", "-c", script], env=env, capture_output=True, text=True)

    def written(self, **kwargs):
        result = self.generate(**kwargs)
        self.assertEqual(result.returncode, 0, result.stderr)
        return parse_properties(self.out.read_text())

    def test_values_come_from_the_stand_env(self):
        """sample stand.env (root mesh-b/AA01/BB02/CC03, port 9001, destination 0x3E8), host 10.0.2.2 | network mesh-b, hierarchy AA01/BB02/CC03, serial 1000, port 9001, host 10.0.2.2, commander, lenient | успешный"""
        props = self.written()
        self.assertEqual(props["networkId"], "mesh-b")
        self.assertEqual(props["root"], "mesh-b")
        self.assertEqual(props["hierarchyPath"], "AA01/BB02/CC03")
        self.assertEqual(props["serial"], "1000")
        self.assertEqual(props["brokerPort"], "9001")
        self.assertEqual(props["brokerHost"], "10.0.2.2")
        self.assertEqual(props["role"], "commander")
        self.assertEqual(props["userId"], "1000")
        self.assertEqual((props["keyId"], props["algorithm"]), ("1", "AES_256_GCM"))
        self.assertEqual(props["binding"], "lenient")

    def test_exactly_the_keys_the_app_reads(self):
        """любой stand.env | набор ключей == ключи StandProvisioner.parse, без лишних | успешный"""
        self.assertEqual(set(self.written()), PROVISION_KEYS)

    def test_root_without_hierarchy_has_an_empty_hierarchy_path(self):
        """TOPIC_ROOT=mesh-a (один сегмент) | networkId=mesh-a, hierarchyPath пустой | граничный"""
        props = self.written(env_text=SAMPLE_ENV.replace("mesh-b/AA01/BB02/CC03", "mesh-a"))
        self.assertEqual((props["networkId"], props["root"], props["hierarchyPath"]), ("mesh-a", "mesh-a", ""))

    def test_serial_is_decimal_for_a_64_bit_destination(self):
        """EDGE_DESTINATION=FFFFFFFFFFFFFFFF | serial=18446744073709551615, не знаковое переполнение bash | граничный"""
        props = self.written(env_text=SAMPLE_ENV.replace("00000000000003E8", "FFFFFFFFFFFFFFFF"))
        self.assertEqual(props["serial"], str(2 ** 64 - 1))

    def test_key_is_64_hex_and_fresh_per_run(self):
        """два запуска без STAND_NETWORK_KEY_HEX | оба ключа 64 hex-символа и они различаются | успешный"""
        first = self.written()["keyHex"]
        second = self.written()["keyHex"]
        self.assertRegex(first, r"^[0-9a-f]{64}$")
        self.assertRegex(second, r"^[0-9a-f]{64}$")
        self.assertNotEqual(first, second)

    def test_overrides_from_the_environment(self):
        """STAND_NETWORK_KEY_HEX, STAND_APP_USER_ID=77, STAND_APP_ROLE=fighter | они попадают в файл | успешный"""
        key = "ab" * 32
        props = self.written(extra={"STAND_NETWORK_KEY_HEX": key, "STAND_APP_USER_ID": "77", "STAND_APP_ROLE": "fighter"})
        self.assertEqual((props["keyHex"], props["userId"], props["role"]), (key, "77", "fighter"))

    def test_bad_inputs_fail_and_write_nothing(self):
        """EDGE_DESTINATION не 16 hex; userId=0; роль general; ключ короче 64 | код выхода != 0, файла нет | отрицательный"""
        cases = [
            {"env_text": SAMPLE_ENV.replace("00000000000003E8", "3E8")},
            {"extra": {"STAND_APP_USER_ID": "0"}},
            {"extra": {"STAND_APP_ROLE": "general"}},
            {"extra": {"STAND_NETWORK_KEY_HEX": "ab" * 31}},
        ]
        for case in cases:
            with self.subTest(case=case):
                self.out.unlink(missing_ok=True)
                self.assertNotEqual(self.generate(**case).returncode, 0)
                self.assertFalse(self.out.exists())

    def test_real_stand_env_matches_the_frames_the_scenarios_send(self):
        """настоящий stand.env и tests/e2e/E2E-01 | serial = получатель (to/...) кадра в десятичном виде, networkId = первый сегмент TOPIC_ROOT, порт = BROKER_PORT | успешный"""
        with mock.patch.dict(os.environ, {}, clear=True):
            env = stand.read_env(REPO / "emulator" / "stand" / "stand.env")
        props = self.written(env_file=REPO / "emulator" / "stand" / "stand.env")
        scenario = stand.cli.load_json(str(REPO / "tests" / "e2e" / "E2E-01-telemetry.json"))
        (line,) = stand.expected_lines(scenario, env["TOPIC_ROOT"])
        destination = re.search(r"/to/([0-9A-F]{16})/", line).group(1)
        self.assertEqual(props["serial"], str(int(destination, 16)))
        self.assertEqual(props["networkId"], env["TOPIC_ROOT"].split("/")[0])
        self.assertEqual(props["brokerPort"], env["BROKER_PORT"])
        self.assertEqual(f'{props["root"]}/{props["hierarchyPath"]}', env["TOPIC_ROOT"])

    def test_broker_properties_generator_is_unchanged(self):
        """stand_app_conf <file> 10.0.2.2 | в файле ровно host, port, user, password (без ключей провижининга) | успешный"""
        env_file = self.dir / "stand.env"
        env_file.write_text(SAMPLE_ENV + "APP_USER=app\nAPP_PASS=pw\n")
        target = self.dir / "broker.properties"
        script = f'set -euo pipefail; . "{LIB}"; stand_app_conf "{target}" 10.0.2.2'
        done = subprocess.run(["bash", "-c", script], env={"PATH": os.environ["PATH"], "STAND_ENV": str(env_file)},
                              capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(target.read_text(), "host=10.0.2.2\nport=9001\nuser=app\npassword=pw\n")


class StandWiring(unittest.TestCase):
    def test_write_app_config_generates_provision_next_to_broker_properties(self):
        """Broker.write_app_config | bash вызван для stand_app_conf и stand_provision_conf, оба пути в app/ | успешный"""
        with tempfile.TemporaryDirectory() as tmp:
            broker = stand.Broker(Path(tmp), {"BROKER_PORT": "8883", "TOPIC_ROOT": "mesh-a/7F10/21A0"}, with_app=True)
            broker.generated = Path(tmp) / "generated"
            (broker.generated / "certs").mkdir(parents=True)
            (broker.generated / "certs" / "ca.crt").write_text("CA")
            with mock.patch.object(stand, "bash") as bash:
                broker.write_app_config()
            scripts = [call.args[0] for call in bash.call_args_list]
            app = Path(tmp) / "app"
            self.assertEqual(scripts, [f'stand_app_conf "{app / "broker.properties"}" 10.0.2.2',
                                       f'stand_provision_conf "{app / "provision.properties"}" 10.0.2.2'])
            self.assertEqual((app / "ca.crt").read_text(), "CA")

    def test_android_start_pushes_provision_before_the_second_launch_and_keeps_the_subscribe_wait(self):
        """Android.start на фейковом adb | провижининг запушен вместе с broker.properties и ca.crt до logcat -c и второго запуска; перед запуском ждём сеть, после него строку подписки | успешный"""
        calls = []
        android = stand.Android(Path("app.apk"), Path("."))
        app_dir = Path("/tmp/app-dir")
        broker = SimpleNamespace(app_dir=app_dir, env={"TOPIC_ROOT": "mesh-a/7F10/21A0", "BROKER_PORT": "8883"})
        waited = []
        with mock.patch.object(android, "adb", side_effect=lambda *args, **kw: calls.append(args) or ""), \
                mock.patch.object(stand.time, "sleep"), \
                mock.patch.object(stand, "wait_for", side_effect=lambda cond, timeout, what: waited.append(what)):
            android.start(broker)
        pushes = [args for args in calls if args[0] == "push"]
        self.assertEqual([Path(args[1]).name for args in pushes], ["broker.properties", "ca.crt", "provision.properties"])
        self.assertEqual({Path(args[2]).parent.as_posix() for args in pushes}, {android.files})
        order = [args[0] for args in calls]
        last_push = max(i for i, name in enumerate(order) if name == "push")
        self.assertLess(last_push, order.index("logcat"))
        self.assertEqual(calls[-1][:2], ("shell", "am"))  # the second launch is still the last thing before waiting
        self.assertEqual(waited, ["the emulator to reach the broker at 10.0.2.2:8883 (its network is down)",
                                  "the app to subscribe"])

    def test_android_start_launches_the_app_once_even_when_it_does_not_subscribe(self):
        """Android.start, подписка не пришла | один запуск приложения после первого (пустого), без повторов; StandError уходит наверх | граничный"""
        calls = []
        android = stand.Android(Path("app.apk"), Path("."))
        broker = SimpleNamespace(app_dir=Path("/tmp/app-dir"), env={"TOPIC_ROOT": "mesh-a/7F10/21A0", "BROKER_PORT": "8883"})

        def wait(cond, timeout, what):
            if what == "the app to subscribe":
                raise stand.StandError("timed out")

        with mock.patch.object(android, "adb", side_effect=lambda *args, **kw: calls.append(args) or ""), \
                mock.patch.object(stand.time, "sleep"), mock.patch.object(stand, "wait_for", side_effect=wait):
            with self.assertRaises(stand.StandError):
                android.start(broker)
        launches = [args for args in calls if args[:3] == ("shell", "am", "start")]
        self.assertEqual(len(launches), 2)  # the one that creates the data directory and the one under test

    def test_android_start_does_not_launch_the_app_while_the_emulator_has_no_network(self):
        """Android.start, сеть эмулятора не поднялась | StandError с причиной «network is down», приложение после очистки данных не запускалось второй раз | отрицательный"""
        calls = []
        android = stand.Android(Path("app.apk"), Path("."))
        broker = SimpleNamespace(app_dir=Path("/tmp/app-dir"), env={"TOPIC_ROOT": "mesh-a/7F10/21A0", "BROKER_PORT": "8883"})

        def wait(cond, timeout, what):
            raise stand.StandError(f"timed out after {timeout:g} s waiting for {what}")

        with mock.patch.object(android, "adb", side_effect=lambda *args, **kw: calls.append(args) or ""), \
                mock.patch.object(stand.time, "sleep"), mock.patch.object(stand, "wait_for", side_effect=wait):
            with self.assertRaises(stand.StandError) as caught:
                android.start(broker)
        self.assertIn("its network is down", str(caught.exception))
        self.assertIn("120 s", str(caught.exception))
        self.assertEqual(len([args for args in calls if args[:3] == ("shell", "am", "start")]), 1)

    def test_broker_reachable_reads_the_exit_status_of_nc_in_the_emulator(self):
        """Android.broker_reachable | «0» от nc значит да, любой другой вывод или пустой ответ adb значит нет; спим секунду только при отказе | граничный"""
        android = stand.Android(Path("app.apk"), Path("."))
        for answer, expected in [("0\n", True), ("1\n", False), ("", False), ("error: no devices\n", False)]:
            with mock.patch.object(android, "adb", return_value=answer) as adb, \
                    mock.patch.object(stand.time, "sleep") as sleep:
                self.assertEqual(android.broker_reachable(8883), expected, answer)
            command = adb.call_args.args[1]
            self.assertIn("nc -w 2 10.0.2.2 8883", command)
            self.assertIs(adb.call_args.kwargs["check"], False)
            self.assertEqual(sleep.called, not expected)

if __name__ == "__main__":
    unittest.main()
