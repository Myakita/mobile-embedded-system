"""Check the loopback-only native thermometer TCP framing and MQTT replay."""
import argparse
import json
import os
from pathlib import Path
import queue
import socket
import struct
import subprocess
import tempfile
import time
import uuid

import paho.mqtt.client as mqtt

import stand
from stand_temperature import stop


def request(op, **fields):
    return {"id": str(uuid.uuid4()), "op": op, "from": "bench-app", "to": "temperature"} | fields


def frame(message):
    data = json.dumps(message).encode()
    return struct.pack("!H", len(data)) + data


def reply(stream):
    prefix = stream.read(2)
    if len(prefix) != 2:
        raise RuntimeError("missing TCP frame header")
    size, = struct.unpack("!H", prefix)
    return json.loads(stream.read(size))


def connect(port):
    for _ in range(50):
        try:
            return socket.create_connection(("127.0.0.1", port), timeout=2)
        except ConnectionRefusedError:
            time.sleep(0.1)
    raise RuntimeError("edge TCP benchmark did not start")


def verify_direct(edge, path):
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        port = reserve.getsockname()[1]
    command = request("RETURN")
    process = subprocess.Popen([edge, "--bench-direct-temperature", str(port), str(path)])
    try:
        with connect(port) as connection, connection.makefile("rb") as stream:
            sample = frame(request("sample"))
            for part in (sample[:1], sample[1:9], sample[9:]):
                connection.sendall(part)
                time.sleep(0.05)
            result = reply(stream)
            if result["celsius"] != 21.5 or result["seconds"] != 5:
                raise RuntimeError(f"unexpected telemetry on TCP: {result}")
            connection.sendall(frame(request("period", version=1, seconds=9)) + frame(command))
            first, second = reply(stream), reply(stream)
            if (first["status"], first["version"], first["seconds"]) != ("applied", 1, 9):
                raise RuntimeError(f"unexpected period response: {first}")
            if second["status"] != "applied" or not second["returned"]:
                raise RuntimeError(f"unexpected RETURN response: {second}")
            print("PASS loopback TCP: fragmented sample and coalesced period/RETURN without broker")
    finally:
        stop(process)
    return command


def verify_mqtt(edge, directory, path, command):
    os.environ.update(EDGE="host", STAND_BIND="127.0.0.1")
    env = stand.read_env(stand.REPO / "emulator/stand/stand.env")
    with stand.Broker(directory, env) as broker:
        process = subprocess.Popen([edge, "--bench-temperature", str(directory / "edge.conf"), str(path)])
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        client.username_pw_set(env["APP_USER"], env["APP_PASS"])
        client.tls_set(str(broker.generated / "certs/ca.crt"))
        replies = queue.Queue()
        client.on_connect = lambda c, u, f, rc, p: c.subscribe("bench/temperature/reply", 1)
        client.on_message = lambda c, u, m: replies.put(json.loads(m.payload))
        try:
            port = int(env["BROKER_PORT"])
            client.connect("127.0.0.1", port)
            client.loop_start()
            log = directory / "broker.log"
            stand.wait_for(lambda: "bench/temperature/request" in log.read_text() and
                           "bench/temperature/reply" in log.read_text(), 10, "benchmark subscriptions")
            client.publish("bench/temperature/request", json.dumps(command), qos=1).wait_for_publish(5)
            response = replies.get(timeout=8)
            wanted = dict(id=command["id"], status="already returned", returned=True, version=1, seconds=9)
            if response != wanted:
                raise RuntimeError(f"unexpected MQTT replay: {response}, expected {wanted}")
            print("PASS TCP to MQTT: same RETURN ID preserved rest state and version")
        finally:
            client.disconnect()
            client.loop_stop()
            stop(process)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("edge", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        directory = Path(work)
        directory.chmod(0o755)
        path = directory / "temperature.state"
        edge = str(args.edge.resolve())
        verify_mqtt(edge, directory, path, verify_direct(edge, path))


if __name__ == "__main__":
    main()
