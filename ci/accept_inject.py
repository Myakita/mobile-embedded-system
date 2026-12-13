#!/usr/bin/env python3
"""Put one telemetry frame on the stand's broker for the manual acceptance run (docs/acceptance/README.md).

R-06  `good`      a sealed frame with known values: 36.72 C, pulse 84, 120/80.
R-09  `wrong-key` the same frame sealed with a key the app does not have: the app must say so and keep its numbers.
R-09  `bad-tag`   the same frame with its last byte (the GCM tag) flipped: the app must call it damaged.
      `plain`     the frame without an envelope (what a stand without `key=` in edge.conf publishes).

The frame is E2E-01's (tests/e2e/E2E-01-telemetry.json); only sequence, timestamp and userId change, so one run
is one new message and the app's duplicate filter does not swallow it. The envelope is flag 0x03 (AAD bound to the
topic tail, protocol/spec/envelope-v1.md), the topic is <root>/telemetry/to/<destination>/from/<serial>.

Needs python3 with `cryptography` (a venv is enough) and mosquitto_pub. The broker is the one of
docs/EMULATOR_ENROLL.md; the network key is `keyHex` of its provision.properties.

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
KINDS = ("good", "wrong-key", "bad-tag", "plain")


def read_properties(path: Path) -> dict:
    lines = (line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)
    return {key.strip(): value.strip() for key, value in lines}


def build_frame(user_id: int, sequence: int, device_serial: "int | None" = None) -> tuple:
    """(wire bytes, deviceSerial, destinationId) of E2E-01's telemetry with a fresh sequence and time."""
    event = next(e for e in json.loads(SCENARIO.read_text())["events"] if e["action"] == "uart.send")
    fields = dict(event["message"]["fields"], sequence=sequence, timestamp=int(time.time()), userId=user_id)
    if device_serial is not None:
        fields["deviceSerial"] = device_serial
    return lmash_v1.encode(fields), fields["deviceSerial"], fields["destinationId"]


def payload_for(kind: str, frame: bytes, topic: str, key_id: int, key: bytes) -> bytes:
    if kind == "plain":
        return frame
    if kind == "wrong-key":
        key = os.urandom(len(key))
    sealed = envelope_v1.seal_aad(key_id, PROFILE, key, os.urandom(12), frame, envelope_v1.topic_tail(topic))
    if kind == "bad-tag":
        sealed = sealed[:-1] + bytes([sealed[-1] ^ 0x01])
    return sealed


def publish(args: argparse.Namespace, topic: str, payload: bytes) -> None:
    command = ["mosquitto_pub", "-h", args.host, "-p", str(args.port), "--cafile", args.ca,
               "-t", topic, "-q", "0", "-s"]
    subprocess.run(command, input=payload, check=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("kind", choices=KINDS)
    parser.add_argument("--provision", required=True, help="provision.properties of the stand (keyHex, keyId)")
    parser.add_argument("--ca", required=True, help="ca.crt of the stand's broker")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8883)
    parser.add_argument("--root", default=ROOT)
    parser.add_argument("--user", type=int, default=1002, help="userId in the frame (the soldier)")
    parser.add_argument("--device-serial", type=int, default=None, help="deviceSerial in the frame (R-03: the registered one)")
    parser.add_argument("--sequence", type=int, default=None, help="default: seconds since 2026-01-01")
    args = parser.parse_args()

    props = read_properties(Path(args.provision))
    sequence = args.sequence if args.sequence is not None else int(time.time()) - 1767225600
    frame, serial, destination = build_frame(args.user, sequence, args.device_serial)
    topic = f"{args.root}/telemetry/to/{destination:016X}/from/{serial:016X}"
    payload = payload_for(args.kind, frame, topic, int(props["keyId"]), bytes.fromhex(props["keyHex"]))
    publish(args, topic, payload)
    print(f"{args.kind}: {len(payload)} bytes to {topic}, sequence {sequence}, user {args.user}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
