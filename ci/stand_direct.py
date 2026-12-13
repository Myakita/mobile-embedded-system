#!/usr/bin/env python3
"""Host acceptance test of the direct channel (protocol: direct-v1 length framing, envelope-v1) against edge, with and without a broker.

A Python client stands for a phone next to the device: it connects to edge's direct port (`direct=` in edge.conf,
STAND_EDGE_DIRECT) and reads the sealed telemetry bodies (92 bytes behind a 2-byte big-endian length). A paho
observer stands for the broker side and is logged in as the app, subscribed to <TOPIC_ROOT>/# at QoS 1; it counts
telemetry only. A second paho client, also logged in as the app (stand_order.Commander), publishes the broker copies
of orders. The device side is edge's UART: the test writes K-1 frames into the pty (Edge.master) and reads what edge
writes out of it.

Checked, in this order:
  - edge started without the broker: it says so, listens on the direct port and reads the UART; telemetry frame 1
    reaches the direct client, and edge never says "connected to";
  - a sealed order over the direct channel reaches the UART byte for byte; the same order sealed again (a new IV)
    is dropped as a duplicate, and nothing reaches the UART;
  - the broker comes back: edge connects, telemetry frame 2 reaches the observer exactly once and the direct client once;
  - one order, two channels (both share edge's memory of (source, sequence)): the broker copy of the order already
    taken over the direct channel is dropped as a duplicate; a newer order from the broker reaches the UART byte for
    byte, and the same newer order over the direct channel is dropped as a duplicate;
  - the broker goes away on the fly: frame 3 still reaches the direct client;
  - the broker is back: telemetry reaches the observer once and the direct client once;
  - refused, each with the UART silent: a plaintext 54-byte order (PLAINTEXT_FORBIDDEN), an order sealed under another
    key (bad tag), an order under an unknown keyId (bad key), a valid telemetry frame sealed under the right key (bad frame).
Needs mosquitto, openssl, python3 with paho-mqtt 2.x and cryptography (make docker-check has them).
"""

from __future__ import annotations

import argparse
import json
import os
import queue
import secrets
import select
import socket
import subprocess
import tempfile
import threading
import time
from pathlib import Path

import stand
from stand_config import Edge
from stand_order import (
    KEY_ID,
    PROFILE,
    SCENARIO,
    Commander,
    ack_topic,
    hex16,
    order_topic,
    scenario_frames,
)
from stand_order import seal as seal_topic

# isort: split

import accept_inject
import envelope_v1
import framing
from sequence_store import SequenceStore

USER_ID = 1002
TIMEOUT = 10.0
SILENCE = 2.0
CONNECT_WAIT = 40.0
BROKER_WAIT = 40.0
RESEND_S = 3.0
TO_UART = "edge: command to uart 54 bytes"
DIRECT_TO_UART = "edge: direct command to uart 54 bytes"
MQTT_DUPLICATE = "edge: dropped command: duplicate"
DIRECT_DUPLICATE = "edge: dropped direct command: duplicate"


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def require(condition: bool, problem: str) -> None:
    if not condition:
        raise RuntimeError(problem)


def wait_log(edge: Edge, line: str, seconds: float) -> None:
    stand.wait_for(lambda: line in edge.text(), seconds, f"edge to print '{line}'")


def mark(edge: Edge, line: str) -> int:
    """How often `line` is in edge's log so far. A line that edge prints again is new only when this count grows."""
    return edge.text().count(line)


def wait_new(edge: Edge, line: str, before: int) -> None:
    stand.wait_for(lambda: mark(edge, line) > before, TIMEOUT, f"edge to print '{line}' again")


class Watcher:
    """The broker side: a paho client logged in as the app, subscribed to the whole topic root at QoS 1."""

    def __init__(self, broker, topic: str) -> None:
        import paho.mqtt.client as mqtt

        self.received = queue.Queue()
        subscribed = threading.Event()
        env = broker.env
        self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        self.client.username_pw_set(env["APP_USER"], env["APP_PASS"])
        self.client.tls_set(str(broker.generated / "certs/ca.crt"))
        self.client.on_connect = lambda c, u, f, r, p: c.subscribe(topic, 1)
        self.client.on_subscribe = lambda c, u, m, r, p: subscribed.set()
        self.client.on_message = self._on_message
        self.client.connect("127.0.0.1", int(env["BROKER_PORT"]))
        self.client.loop_start()
        if not subscribed.wait(5):
            raise RuntimeError("no SUBACK for the observer's subscription")

    def _on_message(self, _client, _user, message) -> None:
        # the observer counts telemetry; the orders the test publishes come back on the same subscription
        if "/telemetry/" in message.topic:
            self.received.put((message.topic, bytes(message.payload)))

    def expect_no_more(self, seconds: float = SILENCE) -> None:
        try:
            topic, _payload = self.received.get(timeout=seconds)
        except queue.Empty:
            return
        raise RuntimeError(f"the broker delivered one more message than expected, on {topic}")

    def close(self) -> None:
        self.client.disconnect()
        self.client.loop_stop()


class Rig:
    """The broker process, started and stopped here (not through Broker.start / Broker.__exit__), and its observer."""

    def __init__(self, broker, work: Path, env: dict) -> None:
        self.broker, self.work = broker, work
        self.port = int(env["BROKER_PORT"])
        self.topic = f"{env['TOPIC_ROOT']}/#"
        self.watcher = Watcher(broker, self.topic)

    def stop_broker(self) -> None:
        self.watcher.close()
        process = self.broker.processes[0]
        process.terminate()
        process.wait(timeout=10)
        stand.wait_for(lambda: not stand.port_open(self.port), 15, "the broker to stop listening")

    def start_broker(self) -> None:
        with open(self.work / "broker2.log", "w") as log:
            self.broker.processes[0] = subprocess.Popen(
                [stand.find_tool("mosquitto"), "-c", str(self.broker.generated / "mosquitto.conf")],
                stdout=log, stderr=subprocess.STDOUT)
        stand.wait_for(lambda: stand.port_open(self.port), 15, "the broker to listen again")
        self.watcher = Watcher(self.broker, self.topic)

    def close(self) -> None:
        self.watcher.close()


def connect_direct(port: int) -> socket.socket:
    return socket.create_connection(("127.0.0.1", port), timeout=TIMEOUT)


def recv_exact(sock: socket.socket, size: int) -> bytes:
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            break
        data += chunk
    return data


def read_body(sock: socket.socket) -> bytes:
    head = recv_exact(sock, 2)
    require(len(head) == 2 and int.from_bytes(head, "big") == framing.DIRECT_BODY,
            f"direct header {head.hex()}, expected a body of {framing.DIRECT_BODY} bytes")
    body = recv_exact(sock, framing.DIRECT_BODY)
    require(len(body) == framing.DIRECT_BODY, f"direct body of {len(body)} bytes, expected {framing.DIRECT_BODY}")
    return body


def expect_closed(sock: socket.socket) -> None:
    require(sock.recv(2) == b"", "the direct client was answered; expected the connection closed")


def expect_silent(sock: socket.socket, seconds: float) -> None:
    sock.settimeout(seconds)
    try:
        data = sock.recv(1)
    except TimeoutError:
        return
    finally:
        sock.settimeout(TIMEOUT)
    raise RuntimeError(f"the direct client got {len(data)} unexpected byte(s) (b'' means closed)")


def write_uart(edge: Edge, frame: bytes) -> None:
    os.write(edge.master, framing.uart_frame(frame))


def read_uart(edge: Edge, seconds: float):
    """The first complete K-1 payload edge writes to its UART within `seconds`, or None."""
    buffer = b""
    deadline = time.monotonic() + seconds
    while True:
        payload, buffer = framing.uart_take(buffer)
        if payload is not None:
            return payload
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return None
        ready, _, _ = select.select([edge.master], [], [], remaining)
        if ready:
            buffer += os.read(edge.master, 4096)


def next_frame(sequences: SequenceStore) -> bytes:
    frame, _serial, _destination = accept_inject.build_frame(USER_ID, sequences.next())
    return frame


def sequence_of(frame: bytes) -> int:
    return int.from_bytes(frame[stand.SEQUENCE_AT:stand.SEQUENCE_AT + 4], "little")


def with_sequence(frame: bytes, sequence: int) -> bytes:
    """`frame` with another sequence (bytes 5..8, uint32 LE). An LMash frame has no checksum to fix up."""
    return frame[:stand.SEQUENCE_AT] + sequence.to_bytes(4, "little") + frame[stand.SEQUENCE_AT + 4:]


def seal_order(keys: dict, order: bytes, key_id: int = KEY_ID) -> bytes:
    profile, key = keys[key_id]
    sealed = envelope_v1.seal(key_id, profile, key, os.urandom(12), order)
    require(sealed[0] == envelope_v1.VERSION,
            f"envelope_v1.seal gives flag {sealed[0]:#04x}, expected 0x01 (envelope_v1.VERSION)")
    return sealed


def observed(rig: Rig, keys: dict) -> bytes:
    topic, payload = rig.watcher.received.get(timeout=TIMEOUT)
    return envelope_v1.open_envelope(keys, payload, envelope_v1.topic_tail(topic))


class Session:
    def __init__(self, work: Path, env: dict, edge_bin: Path, keys: dict, direct_port: int, order: bytes) -> None:
        self.work, self.env, self.keys = work, env, keys
        self.direct_port, self.order = direct_port, order
        self.sequences = SequenceStore(work / "sequence.state")
        self.edge = Edge(edge_bin, work / "edge.conf", work / "edge.log")
        self.rig = None
        self.direct = None

    def send_direct(self, body: bytes) -> None:
        self.direct.sendall(framing.direct_frame(body))

    def publish_order(self, frame: bytes) -> None:
        """`frame` sealed as the app seals a command (flag 0x03, AAD = topic tail) and published at QoS 1."""
        root, serial = self.env["TOPIC_ROOT"], self.env["EDGE_SERIAL"]
        sender = hex16(int(self.env["EDGE_DESTINATION"], 16))
        topic = order_topic(root, serial, sender)
        publisher = Commander(self.rig.broker, ack_topic(root, sender, serial))
        try:
            publisher.publish(topic, seal_topic(self.keys, KEY_ID, topic, frame))
        finally:
            publisher.close()

    def start_without_broker(self) -> None:
        self.rig.stop_broker()
        self.edge.start()
        wait_log(self.edge, "edge: broker not reachable", 30)
        wait_log(self.edge, "edge: direct listening on", 30)
        require("edge: connected to" not in self.edge.text(), "edge says it connected to a broker that is not running")
        self.direct = connect_direct(self.direct_port)
        # edge serves the UART before it accepts a client in the same poll round: wait for the accept.
        wait_log(self.edge, "edge: direct client connected", 10)
        frame = next_frame(self.sequences)
        write_uart(self.edge, frame)
        require(envelope_v1.open_envelope(self.keys, read_body(self.direct), None) == frame,
                "the direct client did not get telemetry frame 1")
        print("PASS start without the broker: direct listening, telemetry to the direct client")

    def command(self) -> None:
        first = seal_order(self.keys, self.order)
        before = mark(self.edge, DIRECT_TO_UART)
        self.send_direct(first)
        wait_new(self.edge, DIRECT_TO_UART, before)
        require(read_uart(self.edge, TIMEOUT) == self.order, "the UART did not get the order byte for byte")
        # the same order under a new IV: another envelope, the same (source, sequence)
        again = seal_order(self.keys, self.order)
        require(again != first, "the second envelope repeats the first one: the IV was not new")
        before = mark(self.edge, DIRECT_DUPLICATE)
        self.send_direct(again)
        wait_new(self.edge, DIRECT_DUPLICATE, before)
        require(read_uart(self.edge, SILENCE) is None, "a re-sealed duplicate order reached the UART")
        print("PASS direct command: 54 bytes on the UART, the re-sealed duplicate dropped")

    def broker_back(self) -> None:
        self.rig.start_broker()
        wait_log(self.edge, "edge: connected to", CONNECT_WAIT)
        frame = next_frame(self.sequences)
        write_uart(self.edge, frame)
        require(observed(self.rig, self.keys) == frame, "the observer did not get telemetry frame 2")
        self.rig.watcher.expect_no_more()
        require(envelope_v1.open_envelope(self.keys, read_body(self.direct), None) == frame,
                "the direct client did not get telemetry frame 2")
        expect_silent(self.direct, SILENCE)
        print("PASS broker back: telemetry once at the observer, once at the direct client")

    def cross_channel(self) -> None:
        """One memory of (source, sequence) for both channels: a copy from the broker of an order taken over the
        direct channel is a duplicate, and so is the direct copy of an order taken from the broker."""
        before = mark(self.edge, MQTT_DUPLICATE)
        self.publish_order(self.order)
        wait_new(self.edge, MQTT_DUPLICATE, before)
        require(read_uart(self.edge, SILENCE) is None, "a broker copy of an order taken over the direct channel reached the UART")
        newer = with_sequence(self.order, sequence_of(self.order) + 1)
        before = mark(self.edge, TO_UART)
        self.publish_order(newer)
        wait_new(self.edge, TO_UART, before)
        require(read_uart(self.edge, TIMEOUT) == newer, "the UART did not get the newer broker order byte for byte")
        before = mark(self.edge, DIRECT_DUPLICATE)
        self.send_direct(seal_order(self.keys, newer))
        wait_new(self.edge, DIRECT_DUPLICATE, before)
        require(read_uart(self.edge, SILENCE) is None, "a direct copy of an order taken from the broker reached the UART")
        print("PASS one memory for both channels: the broker copy and the direct copy are each dropped as duplicates")

    def broker_gone(self) -> None:
        self.rig.stop_broker()
        frame = next_frame(self.sequences)
        write_uart(self.edge, frame)
        require(envelope_v1.open_envelope(self.keys, read_body(self.direct), None) == frame,
                "the direct client did not get telemetry frame 3 while the broker was down")
        print("PASS broker gone: telemetry still reaches the direct client")

    def broker_again(self) -> None:
        self.rig.start_broker()
        self.deliver_until_seen()
        print("PASS broker again: telemetry once at the observer, once at the direct client")

    def deliver_until_seen(self) -> bytes:
        """A new frame every RESEND_S until one reaches the observer; that one exactly once, and once at the direct client."""
        sent = []
        deadline = time.monotonic() + BROKER_WAIT
        while time.monotonic() < deadline:
            frame = next_frame(self.sequences)
            sent.append(frame)
            write_uart(self.edge, frame)
            require(envelope_v1.open_envelope(self.keys, read_body(self.direct), None) == frame,
                    "the direct client did not get the telemetry frame just sent")
            try:
                topic, payload = self.rig.watcher.received.get(timeout=RESEND_S)
            except queue.Empty:
                continue
            opened = envelope_v1.open_envelope(self.keys, payload, envelope_v1.topic_tail(topic))
            require(opened in sent, "the observer got a frame that was never sent")
            self.rig.watcher.expect_no_more()
            expect_silent(self.direct, SILENCE)
            return opened
        raise stand.StandError(f"no telemetry reached the broker within {BROKER_WAIT:g} s")

    def refuse(self, payload: bytes, marker: str) -> None:
        """A direct client that sends `payload` is closed without an answer, edge logs `marker`, the UART stays silent."""
        before = mark(self.edge, marker)
        client = connect_direct(self.direct_port)
        try:
            client.sendall(framing.direct_frame(payload))
            expect_closed(client)
        finally:
            client.close()
        wait_new(self.edge, marker, before)
        require(read_uart(self.edge, SILENCE) is None, f"a refused order ({marker}) reached the UART")

    def refusals(self) -> None:
        self.refuse(self.order, "PLAINTEXT_FORBIDDEN")
        self.refuse(seal_order({KEY_ID: (PROFILE, secrets.token_bytes(32))}, self.order),
                    "edge: dropped direct command: bad tag")
        self.refuse(seal_order({KEY_ID + 1: self.keys[KEY_ID]}, self.order, key_id=KEY_ID + 1),
                    "edge: dropped direct command: bad key")
        self.refuse(seal_order(self.keys, next_frame(self.sequences)), "edge: dropped direct command: bad frame")
        print("PASS refused, UART silent: plaintext order, bad tag, unknown keyId, telemetry instead of an order")

    def close(self) -> None:
        try:
            try:
                if self.direct is not None:
                    self.direct.close()
            finally:
                if self.rig is not None:
                    self.rig.close()
        finally:
            if self.edge.process is not None:
                self.edge.stop()


def run(work: Path, env: dict, edge_bin: Path, keys: dict, direct_port: int, order: bytes) -> None:
    session = Session(work, env, edge_bin, keys, direct_port, order)
    with stand.Broker(work, env) as broker:
        session.rig = Rig(broker, work, env)
        try:
            session.start_without_broker()
            session.command()
            session.broker_back()
            session.cross_channel()
            session.broker_gone()
            session.broker_again()
            session.refusals()
        finally:
            session.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("edge", type=Path, help="the built edge binary")
    args = parser.parse_args()
    key = secrets.token_bytes(32)
    direct_port = free_port()
    os.environ.update(STAND_BIND="127.0.0.1", EDGE="host", STAND_EDGE_KEY=f"{KEY_ID}:{PROFILE}:{key.hex()}",
                      STAND_EDGE_DIRECT=f"127.0.0.1:{direct_port}")
    env = stand.read_env(stand.REPO / "emulator/stand/stand.env")
    missing = [name for name in ("mosquitto", "openssl") if not stand.find_tool(name)]
    if missing:
        raise SystemExit("missing tools: " + ", ".join(missing))
    order, _ack = scenario_frames(json.loads(SCENARIO.read_text()))
    with tempfile.TemporaryDirectory() as work:
        Path(work).chmod(0o755)
        run(Path(work), env, args.edge, {KEY_ID: (PROFILE, key)}, direct_port, order)
    print("PASS direct: start without the broker, telemetry and command, duplicates dropped, plaintext refused")


if __name__ == "__main__":
    main()
