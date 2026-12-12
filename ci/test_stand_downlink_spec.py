"""Unit tests for the downlink part of emulator/stand/lib.sh: the filters edge subscribes to for orders, the ACL that
grants them (edge reads, the app login writes) and the serial=/key= lines of edge.conf.

Stdlib only: bash and python3 run lib.sh on a sample stand.env (STAND_ENV); no broker, no edge.
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

CI_DIR = Path(__file__).resolve().parent
LIB = CI_DIR.parent / "emulator" / "stand" / "lib.sh"

SAMPLE_ENV = """# sample, not the real stand.env
BROKER_PORT=9001
TOPIC_ROOT=mesh-b/AA01/BB02
EDGE_SERIAL=00000000000007D1
EDGE_DESTINATION=00000000000003E8
EDGE_USER=e
EDGE_PASS=ep
APP_USER=a
APP_PASS=ap
SMOKE_ROOT=smoke
AUTH_USER=u
AUTH_PASS=up
STRANGER_USER=s
STRANGER_PASS=sp
"""
KEY = "1:AES-256-GCM:" + "ab" * 32
FILTERS = [
    "mesh-b/command/to/00000000000007D1/from/+",
    "mesh-b/AA01/command/to/00000000000007D1/from/+",
    "mesh-b/AA01/BB02/command/to/00000000000007D1/from/+",
]


class Downlink(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.env_file = self.dir / "stand.env"
        self.env_file.write_text(SAMPLE_ENV)

    def run_lib(self, command, extra=None):
        env = {"PATH": os.environ["PATH"], "STAND_ENV": str(self.env_file), **(extra or {})}
        script = f'set -euo pipefail; . "{LIB}"; {command}'
        return subprocess.run(["bash", "-c", script], env=env, capture_output=True, text=True)

    def acl(self):
        result = self.run_lib(f'mkdir -p "{self.dir}/b"; stand_broker_conf "{self.dir}/b" "{self.dir}/b"')
        self.assertEqual(result.returncode, 0, result.stderr)
        sections, user = {}, None
        for line in (self.dir / "b" / "acl").read_text().splitlines():
            if line.startswith("user "):
                user = line.split()[1]
                sections[user] = []
            elif line:
                sections[user].append(line)
        return sections

    def edge_conf(self, extra=None):
        out = self.dir / "edge.conf"
        result = self.run_lib(f'stand_edge_conf "{out}" 10.0.2.2 /ca.crt', extra)
        return result, out

    def test_one_filter_per_prefix_of_the_root_shortest_first(self):
        """TOPIC_ROOT=mesh-b/AA01/BB02, EDGE_SERIAL=0x7D1 | три фильтра <prefix>/command/to/<serial>/from/+ для префиксов mesh-b, mesh-b/AA01, mesh-b/AA01/BB02 | успешный"""
        result = self.run_lib("stand_downlinks")
        self.assertEqual(result.stdout.split(), FILTERS)

    def test_edge_reads_and_app_writes_the_filters(self):
        """ACL, сгенерированный из sample stand.env | edge: topic read на каждый фильтр, app: topic write на каждый; обратных прав нет | успешный"""
        sections = self.acl()
        for topic in FILTERS:
            self.assertIn(f"topic read {topic}", sections["e"])
            self.assertNotIn(f"topic write {topic}", sections["e"])
            self.assertIn(f"topic write {topic}", sections["a"])
            self.assertNotIn(f"topic read {topic}", sections["a"])

    def test_app_gets_no_write_on_telemetry(self):
        """ACL | у app нет ни одного topic write на telemetry, у stranger нет ни одной строки | успешный"""
        sections = self.acl()
        self.assertEqual([l for l in sections["a"] if "/telemetry/" in l and l.startswith("topic write")], [])
        self.assertEqual(sections["s"], [])

    def test_edge_conf_has_serial_and_no_key_by_default(self):
        """STAND_EDGE_KEY не задан | в edge.conf serial=00000000000007D1, строки key= нет | успешный"""
        result, out = self.edge_conf()
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = out.read_text().splitlines()
        self.assertIn("serial=00000000000007D1", lines)
        self.assertFalse([l for l in lines if l.startswith("key=")])

    def test_edge_conf_takes_the_key_from_the_environment(self):
        """STAND_EDGE_KEY=1:AES-256-GCM:<64 hex> | в edge.conf ровно одна строка key= с этим значением | успешный"""
        result, out = self.edge_conf({"STAND_EDGE_KEY": KEY})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual([l for l in out.read_text().splitlines() if l.startswith("key=")], ["key=" + KEY])

    def test_malformed_key_is_refused_before_anything_is_written(self):
        """STAND_EDGE_KEY: без keyId, неизвестный профиль, не hex | код возврата не 0 для каждого | граничный"""
        for bad in ("AES-256-GCM:abcd", "1:AES-512-GCM:abcd", "1:AES-256-GCM:xyz", "1:AES-256-GCM:"):
            with self.subTest(key=bad):
                result, out = self.edge_conf({"STAND_EDGE_KEY": bad})
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(out.exists())

    def test_edge_conf_filters_match_what_edge_builds(self):
        """topic_root из edge.conf | список фильтров lib.sh == в том же порядке mesh-b..., как строит rpi-app command_subscriptions (ходит по сегментам от корня) | успешный"""
        result, out = self.edge_conf()
        root = [l for l in out.read_text().splitlines() if l.startswith("topic_root=")][0].split("=", 1)[1]
        parts = root.split("/")
        built = ["/".join(parts[:i + 1]) + "/command/to/00000000000007D1/from/+" for i in range(len(parts))]
        self.assertEqual(built, FILTERS)


if __name__ == "__main__":
    unittest.main()
