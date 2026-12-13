"""Host acceptance test of the configuration channel (contract K-4, protocol/spec/config-v1.md), edge against a real broker.

A Python "commander" logs in as the app and publishes retained requests to <root>/config/to/<EDGE_SERIAL>/from/<id>;
edge answers on <root>/config/to/<id>/from/<EDGE_SERIAL>. The request is the first vector of
protocol/vectors/config/config-v1.json (the stand's own identities: device 19AA0221, administrator 7A831204).
edge keeps the applied version in a state file (`state=` in edge.conf, STAND_EDGE_STATE).

Checked, in this order:
  - version 4 is applied: reply APPLIED 4 with the request's id, state file says 4 (R-05 "Applied only after the device
    answered");
  - version 2 is refused VERSION_CONFLICT and still says 4; an out-of-range period is refused INVALID; a request in the name of
    somebody who is no administrator is DENIED (edge's log: the answer goes to that name); garbage gets no answer at all;
  - the broker's ACL: the app cannot send a request in another sender's name, edge cannot write a request topic;
  - R-05: with edge stopped a version 5 request is left retained, edge started later takes it and answers APPLIED 5;
  - R-15: edge restarted on the same state file still holds 5 (version 3 is VERSION_CONFLICT with version 5), and repeating
    version 5 is APPLIED without a change.
Needs mosquitto, mosquitto_pub, openssl, python3 with paho-mqtt 2.x (make docker-check has them).
"""

import argparse
import copy
import json
import os
import pty
import queue
import subprocess
import tempfile
import threading
from pathlib import Path

import stand  # noqa: E402  (puts emulator/ on sys.path)

VECTORS = stand.REPO / "protocol" / "vectors" / "config" / "config-v1.json"


def request_topic(root: str, device: str, sender: str) -> str:
    return f"{root}/config/to/{device}/from/{sender}"


def reply_topic(root: str, sender: str, device: str) -> str:
    return f"{root}/config/to/{sender}/from/{device}"


def base_request() -> dict:
    return copy.deepcopy(json.loads(VECTORS.read_text())[0]["request"])


def make_request(version: int, **changes) -> dict:
    """The vector's request with another version, a fresh id and optional changes (`period`, `sender`)."""
    request = base_request()
    request["version"] = version
    request["id"] = f"00000000-0000-4000-8000-{version:012d}"
    if "period" in changes:
        request["config"]["sensors"]["period"] = changes["period"]
    if "sender" in changes:
        request["from"] = changes["sender"]
    return request


class Edge:
    """The edge binary on a pty (its UART), its output in a log file the checks read."""

    def __init__(self, binary: Path, conf: Path, log: Path) -> None:
        self.binary, self.conf, self.log = binary, conf, log
        self.process = None
        self.master = None

    def start(self) -> None:
        self.master, slave = pty.openpty()
        out = open(self.log, "a")
        self.process = subprocess.Popen([str(self.binary.resolve()), "--uart", os.ttyname(slave), "--config", str(self.conf)],
                                        stdout=out, stderr=subprocess.STDOUT)
        stand.wait_for(lambda: "edge: reading frames from" in self.text(), 30, "edge to open the UART")
        os.close(slave)

    def text(self) -> str:
        return self.log.read_text(errors="replace")

    def stop(self) -> None:
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        if self.master is not None:
            os.close(self.master)
            self.master = None
        # the next start must wait for its own "reading frames" line
        self.log.write_text(self.text().replace("edge: reading frames from", "edge: (stopped) reading frames from"))


class Commander:
    """The app login as a paho client: publishes retained requests, collects the answers."""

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
        self.client.on_message = lambda c, u, m: self.received.put((m.topic, bytes(m.payload)))
        self.client.connect("127.0.0.1", int(env["BROKER_PORT"]))
        self.client.loop_start()
        if not subscribed.wait(5):
            raise RuntimeError("no SUBACK for the config reply topic")

    def send(self, topic: str, payload: bytes) -> None:
        sent = self.client.publish(topic, payload, qos=1, retain=True)
        sent.wait_for_publish(5)
        if not sent.is_published():
            raise RuntimeError(f"publish to {topic} was not acknowledged")

    def answer(self, timeout: float = 20.0) -> dict:
        topic, payload = self.received.get(timeout=timeout)
        return json.loads(payload)

    def silence(self, seconds: float = 2.0) -> bool:
        try:
            self.received.get(timeout=seconds)
        except queue.Empty:
            return True
        return False

    def close(self) -> None:
        self.client.disconnect()
        self.client.loop_stop()


def expect(reply: dict, request: dict, status: str, version: int, error: str = "") -> None:
    wanted = {"id": request["id"], "status": status, "version": version}
    if error:
        wanted["error"] = error
    if reply != wanted:
        raise RuntimeError(f"wrong answer\n  expected: {wanted}\n  got:      {reply}")
    print(f"PASS version {request['version']}: {status} {version}{' ' + error if error else ''}")


def check_state_file(path: Path, version: int) -> None:
    state = json.loads(path.read_text())
    if state.get("appliedVersion") != version or "config" not in state:
        raise RuntimeError(f"state file {path} does not hold version {version}: {state}")
    print(f"PASS state file holds version {version}")


def check_denied(broker, role: str, topic: str, why: str) -> None:
    env = broker.env
    result = subprocess.run(
        [stand.find_tool("mosquitto_pub"), "-V", "mqttv5", "-h", "127.0.0.1", "-p", env["BROKER_PORT"],
         "--cafile", str(broker.generated / "certs/ca.crt"), "-u", env[role + "_USER"], "-P", env[role + "_PASS"],
         "-q", "1", "-t", topic, "-m", "forged", "-d"], check=False, capture_output=True, text=True, timeout=10)
    if "RC:135" not in result.stdout + result.stderr:
        raise RuntimeError(f"expected Not authorized for {role} writing {topic} ({why}): {result.stdout}{result.stderr}")
    print(f"PASS ACL: {why}")


def exchange(commander: Commander, topic: str, request: dict, status: str, version: int, error: str = "") -> None:
    commander.send(topic, json.dumps(request).encode())
    expect(commander.answer(), request, status, version, error)


def denied(commander: Commander, topic: str, edge: Edge) -> None:
    """The answer goes to the sender the request names (here a stranger), whom the broker lets nobody read: the proof is edge's log."""
    before = edge.text().count("edge: config rejected: DENIED")
    commander.send(topic, json.dumps(make_request(5, sender="0000000000000001")).encode())
    stand.wait_for(lambda: edge.text().count("edge: config rejected: DENIED") > before, 10, "edge to refuse the stranger")
    if not commander.silence(1.0):
        raise RuntimeError("the commander received an answer meant for somebody else")
    print("PASS version 5 from a sender who is no administrator: DENIED (edge log), the commander is not told")


def rules(commander: Commander, topic: str, state: Path, edge: Edge) -> None:
    exchange(commander, topic, make_request(4), "APPLIED", 4)
    check_state_file(state, 4)
    exchange(commander, topic, make_request(2), "ERROR", 4, "VERSION_CONFLICT")
    exchange(commander, topic, make_request(5, period=4), "ERROR", 4, "INVALID")
    denied(commander, topic, edge)
    commander.send(topic, b"{")
    if not commander.silence():
        raise RuntimeError("edge answered a message that is not JSON")
    print("PASS garbage: no answer")


def restarts(commander: Commander, topic: str, edge: Edge, state: Path) -> None:
    edge.stop()
    late = make_request(5)
    commander.send(topic, json.dumps(late).encode())
    if not commander.silence(1.0):
        raise RuntimeError("an answer arrived while edge was stopped")
    edge.start()
    expect(commander.answer(), late, "APPLIED", 5)
    check_state_file(state, 5)
    edge.stop()
    edge.start()
    expect(commander.answer(), late, "APPLIED", 5)  # the retained request again: same version, no change
    exchange(commander, topic, make_request(3), "ERROR", 5, "VERSION_CONFLICT")
    print("PASS restart: version 5 survived, an older request is refused")


def run(directory: Path, env: dict, binary: Path) -> None:
    root, device, sender = env["TOPIC_ROOT"], env["EDGE_SERIAL"], env["EDGE_DESTINATION"]
    state = directory / "edge-state.json"
    os.environ["STAND_EDGE_STATE"] = str(state)
    topic, answer = request_topic(root, device, sender), reply_topic(root, sender, device)
    with stand.Broker(directory, env) as broker:
        commander = Commander(broker, answer)
        edge = Edge(binary, directory / "edge.conf", directory / "edge.log")
        edge.start()
        try:
            rules(commander, topic, state, edge)
            check_denied(broker, "APP", request_topic(root, device, "0000000000000001"), "app cannot send a request in another name")
            check_denied(broker, "EDGE", topic, "edge cannot write a request topic")
            restarts(commander, topic, edge, state)
        finally:
            edge.stop()
            commander.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("edge", type=Path, help="the built edge binary")
    args = parser.parse_args()
    os.environ.update(STAND_BIND="127.0.0.1", EDGE="host")
    env = stand.read_env(stand.REPO / "emulator/stand/stand.env")
    missing = [name for name in ("mosquitto", "mosquitto_sub", "mosquitto_pub", "openssl") if not stand.find_tool(name)]
    if missing:
        raise SystemExit("missing tools: " + ", ".join(missing))
    with tempfile.TemporaryDirectory() as work:
        Path(work).chmod(0o755)
        run(Path(work), env, args.edge)
    print("PASS config channel: applied only after the answer, rules, ACL, retained request, restart")


if __name__ == "__main__":
    main()
