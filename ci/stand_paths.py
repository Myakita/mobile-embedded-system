"""Host acceptance test of two network paths (edge's path= lines, contract K-4 config kept across a path switch).

Two TCP relays stand in for the paths: wifi and lte, each on 127.0.0.1 and forwarding to the stand broker. Edge is
configured with both paths (STAND_EDGE_PATHS). The test cuts wifi and checks that edge switches to lte, keeps its
configuration (the retained version request is cleared first, so a version 1 request refused VERSION_CONFLICT can
only come from edge's own state), publishes over lte only, and does not switch back to wifi when wifi comes up again.
Then lte goes down: edge reports all paths down and comes back over wifi on its own. Telemetry frames are counted at
the broker, and the relays count the bytes each path carried.
Needs mosquitto, mosquitto_pub, openssl, python3 with paho-mqtt 2.x (as ci/stand_config.py).
"""

import argparse
import json
import os
import socket
import sys
import tempfile
import time
from pathlib import Path

import stand
from stand_config import (
    Commander,
    Edge,
    exchange,
    expect,
    make_request,
    reply_topic,
    request_topic,
)
from tcp_relay import Relay

REPO = stand.REPO
sys.path.insert(0, str(REPO / "emulator"))

import framing
import lmash_v1
from sequence_store import SequenceStore

SCENARIO = REPO / "tests" / "e2e" / "E2E-01-telemetry.json"
ALL_DOWN = "edge: all paths down"


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def telemetry_frame(store: SequenceStore) -> bytes:
    """E2E-01's telemetry with a fresh sequence and time, framed for the UART (as ci/accept_inject.py builds it)."""
    event = next(e for e in json.loads(SCENARIO.read_text())["events"] if e["action"] == "uart.send")
    fields = dict(event["message"]["fields"], sequence=store.next(), timestamp=int(time.time()))
    return framing.uart_frame(lmash_v1.encode(fields))


def telemetry_lines(broker: stand.Broker) -> list:
    return [line for line in broker.received_lines() if "/telemetry/" in line]


def send_telemetry(edge: Edge, broker: stand.Broker, store: SequenceStore) -> None:
    """One frame into edge's UART; exactly one new line must reach the broker."""
    before = len(telemetry_lines(broker))
    os.write(edge.master, telemetry_frame(store))
    stand.wait_for(lambda: len(telemetry_lines(broker)) > before, 15, "a telemetry line at the broker")
    time.sleep(1)  # a stray extra line would show up here
    added = telemetry_lines(broker)[before:]
    if len(added) != 1:
        raise RuntimeError(f"expected one new line at the broker, got {len(added)}: {added}")


def send_over(edge: Edge, broker: stand.Broker, store: SequenceStore, used: Relay, unused: Relay) -> None:
    """One telemetry frame that goes over relay `used` and not over `unused` (the relays count the bytes they pass)."""
    used_before, unused_before = used.bytes_forwarded, unused.bytes_forwarded
    send_telemetry(edge, broker, store)
    if used.bytes_forwarded <= used_before:
        raise RuntimeError(f"the telemetry frame did not go over path port {used.listen_port}")
    if unused.bytes_forwarded != unused_before:
        raise RuntimeError(f"the telemetry frame went over path port {unused.listen_port}, expected {used.listen_port}")


def mark(edge: Edge, line: str) -> int:
    """How often `line` is in edge's log so far. A line that edge prints again is new only when this count grows."""
    return edge.text().count(line)


def wait_new(edge: Edge, line: str, before: int, seconds: float) -> None:
    stand.wait_for(lambda: mark(edge, line) > before, seconds, f"edge to print '{line}' again")


def wifi_switch(wifi: Relay) -> str:
    return f"edge: switched to path wifi (127.0.0.1:{wifi.listen_port})"


def check_started_over(edge: Edge, wifi: Relay) -> None:
    """edge starts with the first path in the list: the line is printed by BrokerLink::open for path wifi."""
    line = f"edge: connected to 127.0.0.1:{wifi.listen_port}"
    if line not in edge.text():
        raise RuntimeError(f"edge did not start over path wifi: '{line}' is not in its log")


def clear_request(commander: Commander, topic: str) -> None:
    """An empty retained publish removes the retained version request, so a new subscription gets nothing to answer."""
    commander.send(topic, b"")


def wait_switch_to_lte(edge: Edge) -> None:
    stand.wait_for(lambda: "edge: path wifi down" in edge.text() and "edge: switched to path lte" in edge.text(),
                   40, "edge to switch from wifi to lte")
    # A dead path must be marked down at once: if it is not, edge tries wifi a second time and says "down" twice.
    down = edge.text().count("edge: path wifi down")
    if down != 1:
        raise RuntimeError(f"edge reported 'path wifi down' {down} times, expected once (the dead path was retried)")
    if ALL_DOWN in edge.text():
        raise RuntimeError("edge reported all paths down although lte works")


def lte_outage(broker: stand.Broker, commander: Commander, edge: Edge, store: SequenceStore,
               wifi: Relay, lte: Relay, newer: dict) -> None:
    """lte goes down while wifi is up. edge marks lte down and reports all paths down (wifi was marked down before and
    is not tried in the failover), then its retry takes wifi again without anyone asking."""
    down_before, back_before = mark(edge, ALL_DOWN), mark(edge, wifi_switch(wifi))
    lte.stop()
    wait_new(edge, ALL_DOWN, down_before, 40)
    print("PASS и) lte down: edge reports all paths down")
    wait_new(edge, wifi_switch(wifi), back_before, 40)
    expect(commander.answer(60), newer, "APPLIED", 3)
    print("PASS к) wifi back: edge switched to path wifi by itself and heard the commander again")
    send_over(edge, broker, store, wifi, lte)
    print("PASS л) telemetry frame after the return goes over wifi and reaches the broker")


def steps(broker: stand.Broker, commander: Commander, edge: Edge, topic: str, store: SequenceStore,
          wifi: Relay, lte: Relay) -> None:
    applied = make_request(2)
    exchange(commander, topic, applied, "APPLIED", 2)
    print("PASS а) version 2 applied over wifi")
    clear_request(commander, topic)
    send_over(edge, broker, store, wifi, lte)
    print("PASS б) telemetry frame over wifi reaches the broker, none over lte")
    check_started_over(edge, wifi)
    wifi.stop()
    wait_switch_to_lte(edge)
    print("PASS в) wifi down: edge switched to path lte")
    exchange(commander, topic, make_request(1), "ERROR", 2, "VERSION_CONFLICT")
    print("PASS г) version 1 refused VERSION_CONFLICT: the state is kept, and no retained request is left")
    newer = make_request(3)
    exchange(commander, topic, newer, "APPLIED", 3)
    print("PASS д) version 3 applied: edge hears the commander over lte")
    send_over(edge, broker, store, lte, wifi)
    print("PASS е) telemetry frame over lte reaches the broker, none over wifi")
    wifi.start()
    time.sleep(8)
    if "switched to path wifi" in edge.text():
        raise RuntimeError("edge switched back to path wifi after it came up again")
    print("PASS ж) wifi up again: no switch back")
    send_over(edge, broker, store, lte, wifi)
    print("PASS з) telemetry frame after the switch goes over lte, none over wifi")
    lte_outage(broker, commander, edge, store, wifi, lte, newer)


def run(work: Path, env: dict, binary: Path, wifi: Relay, lte: Relay) -> None:
    root, device, sender = env["TOPIC_ROOT"], env["EDGE_SERIAL"], env["EDGE_DESTINATION"]
    topic, answer = request_topic(root, device, sender), reply_topic(root, sender, device)
    store = SequenceStore(work / "sequence.state")
    wifi.start()
    lte.start()
    try:
        with stand.Broker(work, env) as broker:
            commander = Commander(broker, answer)
            edge = Edge(binary, work / "edge.conf", work / "edge.log")
            try:
                edge.start()
                steps(broker, commander, edge, topic, store, wifi, lte)
            finally:
                edge.stop()
                commander.close()
    finally:
        wifi.stop()
        lte.stop()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("edge", type=Path, help="the built edge binary")
    args = parser.parse_args()
    os.environ.update(STAND_BIND="127.0.0.1", EDGE="host")
    env = stand.read_env(REPO / "emulator" / "stand" / "stand.env")
    missing = [name for name in ("mosquitto", "mosquitto_sub", "mosquitto_pub", "openssl") if not stand.find_tool(name)]
    if missing:
        raise SystemExit("missing tools: " + ", ".join(missing))
    wifi_port, lte_port = free_port(), free_port()
    broker_port = int(env["BROKER_PORT"])
    with tempfile.TemporaryDirectory() as work:
        work_path = Path(work)
        work_path.chmod(0o755)
        os.environ["STAND_EDGE_STATE"] = str(work_path / "edge-state.json")
        os.environ["STAND_EDGE_PATHS"] = f"wifi:127.0.0.1:{wifi_port} lte:127.0.0.1:{lte_port}"
        run(work_path, env, args.edge, Relay(wifi_port, broker_port), Relay(lte_port, broker_port))
    print("PASS ip paths: wifi -> lte, config kept, no switch back")


if __name__ == "__main__":
    main()
