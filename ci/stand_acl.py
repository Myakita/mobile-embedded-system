"""Host acceptance test for exact device grants and broker ACL reload."""
import json
import os
import signal
import subprocess
import tempfile
from pathlib import Path

import stand


def check_acl(directory, env):
    root = env["TOPIC_ROOT"]
    suffix = f"/telemetry/to/{env['EDGE_DESTINATION']}/from/{env['EDGE_SERIAL']}"
    old = root + suffix
    moved = root + "/new-group" + suffix
    foreign = env["SMOKE_ROOT"] + suffix
    wrong_recipient = old.replace("/to/" + env["EDGE_DESTINATION"], "/to/0000000000000000")
    wrong_sender = old.rsplit("/", 1)[0] + "/0000000000000000"

    with stand.Broker(directory, env) as broker:
        def client(tool, role, topic, *options):
            return subprocess.run(
                [stand.find_tool(tool), "-h", "127.0.0.1", "-p", env["BROKER_PORT"],
                 "--cafile", str(broker.generated / "certs/ca.crt"), "-V", "mqttv5",
                 "-u", env[role + "_USER"], "-P", env[role + "_PASS"], "-t", topic,
                 "-q", "1", *options], capture_output=True, text=True, timeout=6)

        def publish(role, topic, value, denied=False):
            result = client("mosquitto_pub", role, topic, "-r", "-m", value, "-d")
            if denied:
                if "RC:135" not in result.stdout + result.stderr:
                    raise RuntimeError(f"expected Not authorized PUBACK on {topic}: {result}")
            else:
                result.check_returncode()
                if "RC:135" in result.stdout + result.stderr:
                    raise RuntimeError(f"unexpected denial on {topic}")

        def read(topic, expected):
            result = client("mosquitto_sub", "APP", topic, "-C", "1", "-W", "1")
            if expected is None:
                if result.returncode != 27 or result.stdout:
                    raise RuntimeError(f"expected no delivery on {topic}: {result}")
            else:
                result.check_returncode()
                if result.stdout.strip() != expected:
                    raise RuntimeError(f"unexpected payload on {topic}: {result.stdout}")

        # Seed forbidden addresses with real retained messages using a separate test principal.
        acl = broker.generated / "acl"
        with acl.open("a") as out:
            out.write(f"\nuser {env['AUTH_USER']}\n")
            for topic in (wrong_recipient, wrong_sender):
                out.write(f"topic write {topic}\n")
        broker.processes[0].send_signal(signal.SIGHUP)
        for topic in (wrong_recipient, wrong_sender, foreign):
            publish("AUTH", topic, "foreign")
            publish("EDGE", topic, "forbidden", denied=True)
            read(topic, None)

        publish("EDGE", old, "before-move")
        read(old, "before-move")
        publish("EDGE", moved, "premature", denied=True)

        # Keep the original application subscriber connected across the hierarchy change.
        stand.bash(f'TOPIC_ROOT="$TOPIC_ROOT/new-group"; stand_broker_conf "{broker.generated}" "{broker.generated}"; '
                   f'stand_edge_conf "{directory / "edge.conf"}" 127.0.0.1 "{broker.generated}/certs/ca.crt"')
        with acl.open("a") as out:
            out.write(f"\nuser {env['AUTH_USER']}\ntopic write {old}\n")
        broker.processes[0].send_signal(signal.SIGHUP)
        publish("EDGE", old, "revoked", denied=True)
        publish("AUTH", old, "revoked-read-probe")
        publish("EDGE", moved, "after-move")
        read(old, None)
        read(moved, "after-move")
        stand.wait_for(lambda: any(moved in line for line in broker.received_lines()), 5,
                       "existing subscription to receive the new grant")

        if any("revoked-read-probe".encode().hex() in line for line in broker.received_lines()):
            raise RuntimeError("existing subscriber retained access to revoked topic")

        # A denial at the broker alone must not disguise a missing check on edge.
        scenario = json.loads((stand.REPO / "tests/e2e/E2E-01-telemetry.json").read_text())
        good = bytes.fromhex(scenario["events"][1]["message"]["wireHex"])
        events = [scenario["events"][0]]
        for offset in (stand.SERIAL_AT, stand.DESTINATION_AT):
            frame = bytearray(good)
            frame[offset] ^= 1
            events.extend([{"action": "uart.send", "port": "sensor", "hex": frame.hex()},
                           {"action": "stdout.expect", "text": "publish topic is not assigned to this device",
                            "timeout_ms": 3000}])
        events.extend(scenario["events"][1:])
        scenario["events"] = events
        path = directory / "denied.json"
        path.write_text(json.dumps(scenario))
        problem = stand.run_cli(path, directory)
        if problem:
            raise RuntimeError(problem)
        stand.wait_for(lambda: any(moved in line and good.hex() in line for line in broker.received_lines()),
                       5, "edge publishing only on its new assignment")


if __name__ == "__main__":
    os.environ["STAND_BIND"] = "127.0.0.1"
    env = stand.read_env(stand.REPO / "emulator/stand/stand.env")
    with tempfile.TemporaryDirectory() as work:
        # A broker started by root drops privileges before loading the test credentials.
        Path(work).chmod(0o755)
        check_acl(Path(work), env)
    print("PASS device ID checks, broker grants, foreign network isolation and ACL reload")
