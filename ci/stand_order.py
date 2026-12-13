"""Host acceptance test of the order path: commander -> broker -> edge -> UART, and the ACK back.

A Python "commander" logs in as the app and publishes sealed orders (envelope flag 0x03, AAD bound to the
topic tail) to <root>/command/to/<EDGE_SERIAL>/from/<id>. edge runs with a key (STAND_EDGE_KEY), so it takes only
sealed orders, writes an accepted one to the UART as a K-1 frame and seals what it publishes. The scenario
tests/orders/ORDER-01-ack.json (emulator/cli.py, `uart.expect` / `uart.send`) plays the device: it waits for the
order on the UART and answers with an ACK; the commander then decrypts the ACK from the telemetry topic.

Checked, in this order:
  - five orders edge must drop (unknown keyId, foreign key, envelope re-addressed to another sender, plain 54
    bytes, a sealed frame for another destination): none of them reaches the UART, because the first frame the
    scenario sees is the valid order, and edge prints `edge: dropped command: <reason>` for each, exactly once;
  - the valid order reaches the UART byte for byte (`uart.expect`);
  - the ACK arrives sealed (flag 0x03, QoS 1), opens under the topic it came on, is the frame the scenario sent
    and says ackedSequence = the order's sequence, ackResult = 0, destinationId = the commander;
  - the broker's ACL: the app cannot write another serial's command topic or any telemetry topic, edge cannot
    write a command topic to itself (MQTT 5 PUBACK reason 135, as ci/stand_acl.py).
Needs mosquitto, mosquitto_pub, openssl, python3 with paho-mqtt 2.x and cryptography (make docker-check has both).
"""

import argparse
import os
import queue
import re
import secrets
import shutil
import subprocess
import sys
import threading
from pathlib import Path

import stand  # noqa: E402  (puts emulator/ on sys.path)

import envelope_v1  # noqa: E402
import lmash_v1  # noqa: E402

SCENARIO = stand.REPO / "tests" / "orders" / "ORDER-01-ack.json"
KEY_ID = 1
PROFILE = "AES-256-GCM"
FLAG_TOPIC_AAD = envelope_v1.VERSION_AAD
ENVELOPE_SIZE = 92
OTHER_SERIAL = "0000000000000001"
DROP = "edge: dropped command: "
TO_UART = "edge: command to uart 54 bytes"


def hex16(value: int) -> str:
    return f"{value:016X}"


def order_topic(root: str, serial: str, sender: str) -> str:
    return f"{root}/command/to/{serial}/from/{sender}"


def ack_topic(root: str, destination: str, serial: str) -> str:
    return f"{root}/telemetry/to/{destination}/from/{serial}"


def scenario_frames(scenario: dict) -> tuple:
    """(order, ack) wire bytes the scenario expects on the UART and sends back."""
    events = {event["action"]: event for event in scenario["events"] if event["action"].startswith("uart.")}
    return (bytes.fromhex(events["uart.expect"]["message"]["wireHex"]),
            bytes.fromhex(events["uart.send"]["message"]["wireHex"]))


def with_destination(frame: bytes, destination: int) -> bytes:
    """`frame` addressed to another destinationId (bytes 29..36, uint64 LE)."""
    return frame[:stand.DESTINATION_AT] + destination.to_bytes(8, "little") + frame[stand.DESTINATION_AT + 8:]


def seal(keys: dict, key_id: int, topic: str, frame: bytes) -> bytes:
    profile, key = keys[key_id]
    return envelope_v1.seal_aad(key_id, profile, key, os.urandom(12), frame, envelope_v1.topic_tail(topic))


def negative_orders(root: str, serial: str, sender: int, keys: dict, order: bytes) -> list:
    """(label, topic, payload, reason edge logs) of each order that must be dropped."""
    topic = order_topic(root, serial, hex16(sender))
    elsewhere = order_topic(root, serial, hex16(sender + 1))
    stranger = {KEY_ID: (PROFILE, secrets.token_bytes(32))}
    other_destination = with_destination(order, int(OTHER_SERIAL, 16))
    return [
        ("unknown keyId", topic, seal({9: keys[KEY_ID]}, 9, topic, order), "bad key"),
        ("foreign key bytes", topic, seal(stranger, KEY_ID, topic, order), "bad tag"),
        ("re-addressed envelope", elsewhere, seal(keys, KEY_ID, topic, order), "bad tag"),
        ("plain 54 bytes", topic, order, "plaintext not allowed"),
        ("other destination", topic, seal(keys, KEY_ID, topic, other_destination), "wrong destination serial"),
    ]


def log_lines(path: Path) -> list:
    """Lines of the log; in the guest the console prompt can sit in front of edge's text on the same line
    ("qemux86-64 login: edge: dropped command: bad key"), so a line is cut to start at "edge: "."""
    lines = [line.strip() for line in path.read_text(errors="replace").splitlines()]
    return [line[line.index("edge: "):] if "edge: " in line else line for line in lines]


def check_log(lines: list, negatives: list) -> None:
    """Every dropped order logged once with its reason, nothing else dropped, exactly one order written."""
    expected = sorted(DROP + reason for *_, reason in negatives)
    dropped = sorted(line for line in lines if line.startswith(DROP))
    if dropped != expected:
        raise RuntimeError(f"edge dropped other commands than expected\n  expected: {expected}\n  got: {dropped}")
    written = lines.count(TO_UART)
    if written != 1:
        raise RuntimeError(f"expected exactly one '{TO_UART}', got {written}")


class Commander:
    """The app login as a paho client: publishes orders, collects what arrives on the ACK topic."""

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
        self.client.on_message = lambda c, u, m: self.received.put((m.topic, m.qos, bytes(m.payload)))
        self.client.connect("127.0.0.1", int(env["BROKER_PORT"]))
        self.client.loop_start()
        if not subscribed.wait(5):
            raise RuntimeError("no SUBACK for the ACK topic")

    def publish(self, topic: str, payload: bytes) -> None:
        sent = self.client.publish(topic, payload, qos=1)
        sent.wait_for_publish(5)
        if not sent.is_published():
            raise RuntimeError(f"publish to {topic} was not acknowledged")

    def close(self) -> None:
        self.client.disconnect()
        self.client.loop_stop()


def check_ack(message: tuple, topic: str, keys: dict, expected: bytes, order: bytes, sender: int) -> None:
    got_topic, qos, payload = message
    if got_topic != topic or qos != 1:
        raise RuntimeError(f"ACK arrived on {got_topic} with QoS {qos}, expected {topic} with QoS 1")
    if len(payload) != ENVELOPE_SIZE or payload[0] != FLAG_TOPIC_AAD:
        raise RuntimeError(f"ACK is not a flag 0x03 envelope of {ENVELOPE_SIZE} bytes: {payload.hex()}")
    plain = envelope_v1.open_envelope(keys, payload, envelope_v1.topic_tail(got_topic))
    if plain != expected:
        raise RuntimeError(f"ACK frame differs from the one the device sent: {plain.hex()}")
    ack = lmash_v1.read_ack(plain)
    order_sequence = int.from_bytes(order[stand.SEQUENCE_AT:stand.SEQUENCE_AT + 4], "little")
    if ack != {"ackedSequence": order_sequence, "ackResult": 0}:
        raise RuntimeError(f"wrong ACK content: {ack}")
    if int.from_bytes(plain[stand.DESTINATION_AT:stand.DESTINATION_AT + 8], "little") != sender:
        raise RuntimeError("ACK is not addressed to the commander")
    print(f"PASS ACK for order {order_sequence}: sealed (0x03, QoS 1), opens under its topic, result 0")


def check_denied(broker, role: str, topic: str, why: str) -> None:
    env = broker.env
    result = subprocess.run(
        [stand.find_tool("mosquitto_pub"), "-V", "mqttv5", "-h", "127.0.0.1", "-p", env["BROKER_PORT"],
         "--cafile", str(broker.generated / "certs/ca.crt"), "-u", env[role + "_USER"], "-P", env[role + "_PASS"],
         "-q", "1", "-t", topic, "-m", "forged", "-d"], check=False, capture_output=True, text=True, timeout=10)
    if "RC:135" not in result.stdout + result.stderr:
        raise RuntimeError(f"expected Not authorized for {role} writing {topic} ({why}): {result.stdout}{result.stderr}")
    print(f"PASS ACL: {why}")


def edge_is_qemu() -> bool:
    return os.environ.get("EDGE") == "qemu"


def edge_wait(host_seconds: int) -> int:
    """Timeout for edge's lines and the ACK: 240 s when edge boots in QEMU, host_seconds on the host."""
    return 240 if edge_is_qemu() else host_seconds


def start_cli(directory: Path, edge: "Path | None") -> subprocess.Popen:
    env = dict(os.environ, STAND_EDGE_CONF=str(directory / "edge.conf"), QEMU_FWCFG_DIR=str(directory / "fwcfg"))
    if edge is not None:
        env.update(EDGE_BIN=str(edge.resolve()), EDGE="host")
    log = open(directory / "emu.log", "w")
    return subprocess.Popen([sys.executable, str(stand.REPO / "emulator" / "cli.py"), "run", str(SCENARIO)],
                            cwd=stand.REPO, env=env, stdout=log, stderr=subprocess.STDOUT)


def stop_cli(emu: subprocess.Popen) -> None:
    if emu.poll() is None:
        emu.terminate()
    try:
        emu.wait(timeout=10)
    except subprocess.TimeoutExpired:
        emu.kill()
        emu.wait()


def wait_for_edge(emu: subprocess.Popen, log: Path) -> None:
    """The scenario's first event, `edge: reading frames from`: broker connected, subscribed, tty open."""
    def ready():
        if emu.poll() is not None:
            raise RuntimeError("cli.py run ended before edge was ready:\n" + log.read_text(errors="replace")[-2000:])
        return "PASS events[0]" in log.read_text(errors="replace")
    stand.wait_for(ready, edge_wait(60), "edge to open the UART")


def wait_for_subscription(broker, root: str, serial: str) -> None:
    """Orders are not retained: one published before the broker has edge's subscription is lost. edge prints
    "reading frames from" right after it asks for the subscription, which in the guest on a runner is not yet
    enough (the first negative order went missing there), so wait for the broker's own log line."""
    pattern = re.compile(rf"\bedge \d+ {re.escape(root)}/command/to/{serial}/from/\+")
    stand.wait_for(lambda: pattern.search((broker.dir / "broker.log").read_text(errors="replace")) is not None,
                   edge_wait(30), "the broker to log edge's subscription to its command topic")


def run(directory: Path, env: dict, edge: "Path | None", keys: dict) -> None:
    order, ack = scenario_frames(stand.cli.load_json(str(SCENARIO)))
    sender = int(env["EDGE_DESTINATION"], 16)
    serial, root = env["EDGE_SERIAL"], env["TOPIC_ROOT"]
    topic = order_topic(root, serial, hex16(sender))
    answer = ack_topic(root, hex16(sender), serial)
    negatives = negative_orders(root, serial, sender, keys, order)
    with stand.Broker(directory, env) as broker:
        commander = Commander(broker, answer)
        emu = start_cli(directory, edge)
        try:
            wait_for_edge(emu, directory / "emu.log")
            wait_for_subscription(broker, root, serial)
            for _label, where, payload, _reason in negatives:
                commander.publish(where, payload)
            commander.publish(topic, seal(keys, KEY_ID, topic, order))
            check_ack(commander.received.get(timeout=edge_wait(20)), answer, keys, ack, order, sender)
            if emu.wait(timeout=20) != 0:
                raise RuntimeError("the scenario failed:\n" + (directory / "emu.log").read_text(errors="replace")[-2000:])
            check_log(log_lines(directory / "emu.log"), negatives)
            print(f"PASS {len(negatives)} orders dropped with their reasons, one order on the UART byte for byte")
            check_denied(broker, "APP", order_topic(root, OTHER_SERIAL, hex16(sender)), "app cannot order another serial")
            check_denied(broker, "APP", answer, "app cannot write telemetry")
            check_denied(broker, "EDGE", topic, "edge cannot write its own command topic")
        finally:
            stop_cli(emu)
            commander.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("edge", type=Path, nargs="?",
                        help="the built edge binary (required unless EDGE=qemu, then the image in IMAGE_DIR runs)")
    args = parser.parse_args()
    if edge_is_qemu():
        if not os.environ.get("IMAGE_DIR"):
            raise SystemExit("EDGE=qemu needs IMAGE_DIR=<dir with bzImage and rootfs.ext4[.zst]>")
        edge = None
    else:
        if args.edge is None:
            raise SystemExit("edge binary path is required (or set EDGE=qemu with IMAGE_DIR)")
        edge = args.edge
        os.environ["EDGE"] = "host"
    key = secrets.token_bytes(32)
    os.environ.update(STAND_BIND="127.0.0.1", STAND_EDGE_KEY=f"{KEY_ID}:{PROFILE}:{key.hex()}")
    env = stand.read_env(stand.REPO / "emulator/stand/stand.env")
    missing = [name for name in ("mosquitto", "mosquitto_sub", "mosquitto_pub", "openssl") if not stand.find_tool(name)]
    if missing:
        raise SystemExit("missing tools: " + ", ".join(missing))
    # under build/ so that CI uploads the logs of a red run (stand.yml, stand-report)
    work = stand.REPO / "build" / "stand-order"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    work.chmod(0o755)
    run(work, env, edge, {KEY_ID: (PROFILE, key)})
    print("PASS order path: sealed order to the UART, sealed ACK back, drops and ACL")


if __name__ == "__main__":
    main()
