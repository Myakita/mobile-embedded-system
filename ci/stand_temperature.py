"""Verify the isolated thermometer across TLS broker and instrument restarts."""

import argparse
import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import tempfile
import threading
import time
import uuid

import paho.mqtt.client as mqtt

import stand


ROOT = "bench/temperature/"


def verify_exchange(broker, version, seconds, configure=False, measure_cadence=False):
    replies = queue.Queue()
    samples = queue.Queue()
    subscribed = threading.Event()
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    client.username_pw_set(broker.env["APP_USER"], broker.env["APP_PASS"])
    client.tls_set(str(broker.generated / "certs/ca.crt"))
    client.on_connect = lambda c, u, f, r, p: c.subscribe([(ROOT + "reply", 1), (ROOT + "sample", 0)])
    client.on_subscribe = lambda c, u, m, r, p: subscribed.set()
    client.message_callback_add(ROOT + "reply", lambda c, u, m: replies.put(json.loads(m.payload)))
    client.message_callback_add(ROOT + "sample",
                                lambda c, u, m: samples.put((time.monotonic(), json.loads(m.payload))))
    client.connect("127.0.0.1", int(broker.env["BROKER_PORT"]))
    client.loop_start()

    def expect(op, status, expected_version, expected_seconds, returned, *, request_id=None, **fields):
        request_id = request_id or str(uuid.uuid4())
        request = {"id": request_id, "op": op, "from": "bench-app", "to": "temperature", **fields}
        publication = client.publish(ROOT + "request", json.dumps(request), qos=1)
        publication.wait_for_publish(5)
        reply = replies.get(timeout=5)
        expected = dict(id=request_id, status=status, version=expected_version,
                        seconds=expected_seconds, returned=returned)
        if expected != reply:
            raise RuntimeError(f"{op}: expected {expected}, got {reply}")

    def validate_interval(seconds):
        while not samples.empty():
            samples.get_nowait()
        first, _ = samples.get(timeout=15)
        second, _ = samples.get(timeout=15)
        measured = second - first
        if abs(measured - seconds) > 0.65:
            raise RuntimeError(f"sample interval was {measured:.3f} s, expected {seconds} s")
        print(f"PASS sample interval: {measured:.3f} s, expected {seconds} s")

    try:
        if not subscribed.wait(5):
            raise RuntimeError("no SUBACK for bench topics")
        _, sample = samples.get(timeout=15)
        if sample["celsius"] != 21.5:
            raise RuntimeError(f"unexpected synthetic sample: {sample}")
        expect("status", "applied", version, seconds, not configure)
        if configure:
            if measure_cadence:
                validate_interval(seconds)
            for _ in range(2):
                expect("period", "applied", 1, 6, False, version=1, seconds=6)
            if measure_cadence:
                validate_interval(6)
            expect("period", "version conflict", 1, 6, False, version=1, seconds=7)
            reject_unauthorized_publish(broker)
            expect("status", "applied", 1, 6, False)
            expect("RETURN", "denied", 1, 6, False, **{"from": "other-bench-client"})
            expect("RETURN", "denied", 1, 6, False, to="other-virtual-sensor")
            return_id = str(uuid.uuid4())
            expect("RETURN", "applied", 1, 6, True, request_id=return_id)
            expect("RETURN", "already returned", 1, 6, True, request_id=return_id)
            print("PASS virtual RETURN: wrong sender and recipient denied, duplicate preserved state")
    finally:
        client.disconnect()
        client.loop_stop()


def reject_unauthorized_publish(broker):
    env = broker.env
    request = {"id": str(uuid.uuid4()), "op": "RETURN", "from": "bench-app", "to": "temperature"}
    result = subprocess.run(
        [stand.find_tool("mosquitto_pub"), "-V", "mqttv5", "-h", "127.0.0.1",
         "-p", env["BROKER_PORT"], "--cafile", str(broker.generated / "certs/ca.crt"),
         "-u", env["AUTH_USER"], "-P", env["AUTH_PASS"], "-q", "1",
         "-t", ROOT + "request", "-m", json.dumps(request), "-d"],
         capture_output=True, text=True, timeout=10,
    )
    if "RC:135" not in result.stdout + result.stderr:
        raise RuntimeError("expected an authorization failure for a different MQTT account")
    print("PASS TLS ACL: rejected forged bench sender from a different MQTT account")


def stop(process):
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--edge", type=Path, help="test the native edge benchmark mode")
    args = parser.parse_args()
    os.environ["STAND_BIND"] = "127.0.0.1"
    os.environ["EDGE"] = "host"
    env = stand.read_env(stand.REPO / "emulator/stand/stand.env")
    missing = [name for name in ("mosquitto", "mosquitto_sub", "mosquitto_pub", "openssl")
               if not stand.find_tool(name)]
    if missing:
        raise SystemExit("missing tools: " + ", ".join(missing))

    with tempfile.TemporaryDirectory() as work:
        directory = Path(work)
        directory.chmod(0o755)
        if args.edge:
            command = [str(args.edge.resolve()), "--bench-temperature",
                       str(directory / "edge.conf"), str(directory / "sensor.state")]
        else:
            command = [sys.executable, str(stand.REPO / "emulator/stand/temperature.py"),
                       str(directory / "edge.conf"), str(directory / "sensor.sqlite")]
        with stand.Broker(directory, env) as broker:
            sensor = subprocess.Popen(command)
            try:
                verify_exchange(broker, version=0, seconds=5, configure=True, measure_cadence=bool(args.edge))
                stop(broker.processes[0])
                port = int(env["BROKER_PORT"])
                if stand.port_open(port):
                    raise RuntimeError("TLS listener remained available after stopping the broker")
                broker.processes[0] = subprocess.Popen(
                    [stand.find_tool("mosquitto"), "-c", str(broker.generated / "mosquitto.conf")],
                    stdout=broker.broker_log, stderr=subprocess.STDOUT,
                )
                stand.wait_for(lambda: stand.port_open(port), 8, "restarted TLS listener")
                verify_exchange(broker, version=1, seconds=6)
            finally:
                stop(sensor)
            print("PASS TLS broker restart: original thermometer resumed telemetry and replies")

            sensor = subprocess.Popen(command)
            try:
                verify_exchange(broker, version=1, seconds=6)
            finally:
                stop(sensor)
            print("PASS thermometer restart: versioned period and RETURN persisted")


if __name__ == "__main__":
    main()
