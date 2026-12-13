#!/usr/bin/env python3
"""Put one telemetry frame on the stand's broker for the manual acceptance run (docs/acceptance/README.md).

R-06  `good`      a sealed frame with known values: 36.72 C, pulse 84, 120/80.
R-09  `wrong-key` the same frame sealed with a random key under another keyId (the app does not know it): the app must
                  say so and keep its numbers. Phrase: «another keyId».
R-09  `bad-tag`   the same frame, same keyId, with its last byte (the GCM tag) flipped: the app must call it damaged.
                  Phrase: «same keyId, damaged tag».
R-08  `check-in-response` the device's out-of-turn telemetry (flag 0x80) that answers CHECK_IN: sealed as `good`.
      `plain`     the frame without an envelope (what a stand without `key=` in edge.conf publishes).

The frame is E2E-01's (tests/e2e/E2E-01-telemetry.json); only sequence, timestamp and userId change, so one run
is one new message and the app's duplicate filter does not swallow it. The envelope is flag 0x03 (AAD bound to the
topic tail, protocol/spec/envelope-v1.md), the topic is <root>/telemetry/to/<destination>/from/<serial>.

Needs python3 with `cryptography` (a venv is enough) and mosquitto_pub. The broker is the one of
docs/EMULATOR_ENROLL.md; the network key is `keyHex` of its provision.properties.
A broker with ACL and no anonymous login (the stand of `make demo`, `make fullstand`) needs --mqtt-user and
--mqtt-password of the login that may write the frame's telemetry topic (edge's), and the frame's own serial:
leave --device-serial out, E2E-01's one is the stand's EDGE_SERIAL.

  ci/accept_inject.py good --provision /tmp/mes-enroll/provision.properties --ca /tmp/mes-enroll/certs/ca.crt
"""

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "emulator"))

import envelope_v1  # noqa: E402
import lmash_v1  # noqa: E402

PROFILE = "AES-256-GCM"
SCENARIO = REPO / "tests" / "e2e" / "E2E-01-telemetry.json"
ROOT = "mesh-a/7F10/21A0"
KINDS = ("good", "wrong-key", "bad-tag", "plain", "check-in-response")


def read_properties(path: Path) -> dict:
    lines = (line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)
    return {key.strip(): value.strip() for key, value in lines}


def build_frame(user_id: int, sequence: int, device_serial: "int | None" = None, flags: "int | None" = None) -> tuple:
    """(wire bytes, deviceSerial, destinationId) of E2E-01's telemetry with a fresh sequence and time.
    flags=None leaves the scenario's flags byte as it is."""
    event = next(e for e in json.loads(SCENARIO.read_text())["events"] if e["action"] == "uart.send")
    fields = dict(event["message"]["fields"], sequence=sequence, timestamp=int(time.time()), userId=user_id)
    if device_serial is not None:
        fields["deviceSerial"] = device_serial
    if flags is not None:
        fields["flags"] = flags
    return lmash_v1.encode(fields), fields["deviceSerial"], fields["destinationId"]


def payload_for(kind: str, frame: bytes, topic: str, key_id: int, key: bytes) -> bytes:
    if kind == "plain":
        return frame
    if kind == "wrong-key":
        key = os.urandom(len(key))
        key_id += 1
    sealed = envelope_v1.seal_aad(key_id, PROFILE, key, os.urandom(12), frame, envelope_v1.topic_tail(topic))
    if kind == "bad-tag":
        sealed = sealed[:-1] + bytes([sealed[-1] ^ 0x01])
    return sealed


def publish_command(args: argparse.Namespace, topic: str) -> list:
    command = ["mosquitto_pub", "-h", args.host, "-p", str(args.port), "--cafile", args.ca,
               "-t", topic, "-q", "0", "-s"]
    if args.mqtt_user:
        command += ["-u", args.mqtt_user, "-P", args.mqtt_password]
    return command


def publish(args: argparse.Namespace, topic: str, payload: bytes) -> None:
    subprocess.run(publish_command(args, topic), input=payload, check=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("kind", choices=KINDS)
    parser.add_argument("--provision", required=True, help="provision.properties of the stand (keyHex, keyId)")
    parser.add_argument("--ca", required=True, help="ca.crt of the stand's broker")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8883)
    parser.add_argument("--root", default=ROOT)
    parser.add_argument("--mqtt-user", default=None, help="broker login, for a broker with ACL (`make demo` prints it); the user "
                        "must be allowed to write the telemetry topic of the frame: edge's login, not the app's")
    parser.add_argument("--mqtt-password", default=None, help="password for --mqtt-user")
    parser.add_argument("--user", type=int, default=1002, help="userId in the frame (the soldier)")
    parser.add_argument("--device-serial", type=int, default=None, help="deviceSerial in the frame (R-03: the registered one)")
    parser.add_argument("--sequence", type=int, default=None, help="default: seconds since 2026-01-01")
    args = parser.parse_args()
    if bool(args.mqtt_user) != bool(args.mqtt_password):
        parser.error("--mqtt-user and --mqtt-password go together")

    props = read_properties(Path(args.provision))
    sequence = args.sequence if args.sequence is not None else int(time.time()) - 1767225600
    flags = lmash_v1.FLAG_CHECK_IN_RESPONSE if args.kind == "check-in-response" else None
    frame, serial, destination = build_frame(args.user, sequence, args.device_serial, flags)
    topic = f"{args.root}/telemetry/to/{destination:016X}/from/{serial:016X}"
    payload = payload_for(args.kind, frame, topic, int(props["keyId"]), bytes.fromhex(props["keyHex"]))
    publish(args, topic, payload)
    print(f"{args.kind}: {len(payload)} bytes to {topic}, sequence {sequence}, user {args.user}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
