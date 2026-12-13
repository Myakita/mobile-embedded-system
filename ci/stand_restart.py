"""Restart of edge with its state kept: a config version applied before a restart is still held after it (R-15), and the
telemetry sequence goes on from the last issued value (SequenceStore, protocol/spec/lmash-v1.md).

  EDGE=host  python3 ci/stand_restart.py <edge binary>   edge on this host (the default)
  EDGE=qemu  IMAGE_DIR=<dir> python3 ci/stand_restart.py  the image in QEMU (yocto/run-qemu.sh); its rootfs is copied per run

Checked, in this order:
  - version 2 is applied (APPLIED 2) and two telemetry frames reach the broker;
  - the retained version 2 request is removed before edge is stopped, so a restarted edge cannot answer from the broker;
  - edge is stopped and started: its log says it restored version 2 from its state file after the restart;
  - version 1 is refused VERSION_CONFLICT: the state file kept the applied version; version 3 is then APPLIED 3;
  - a new SequenceStore on the same state file goes on: four telemetry frames at the broker, and their sequences are
    exactly the first two issued numbers followed by the next two.
Needs mosquitto, mosquitto_pub, openssl, python3 with paho-mqtt 2.x (as ci/stand_config.py); qemu mode also zstd when
IMAGE_DIR holds only rootfs.ext4.zst.
"""

import argparse
import json
import os
import pty
import shutil
import signal
import subprocess
import time
from pathlib import Path

import stand

# isort: split

import framing
import lmash_v1
from sequence_store import SequenceStore
from stand_config import (
    Commander,
    Edge,
    exchange,
    make_request,
    reply_topic,
    request_topic,
)

SCENARIO = stand.REPO / "tests" / "e2e" / "E2E-01-telemetry.json"
GUEST_STATE = "/etc/edge/state.json"
MODES = ("host", "qemu")
BOOT_WAIT_S = 240
STATE_LOG = "edge: config state version 2"


class QemuEdge:
    """The image in QEMU (yocto/run-qemu.sh) with a pty as the guest's extra UART. Its rootfs is a copy kept between
    boots, so the guest's files (the edge state) survive a restart. Every boot writes its own log."""

    def __init__(self, work: Path, image_dir: Path) -> None:
        self.work, self.image_dir = work, image_dir
        self.rootfs = work / "rootfs.ext4"
        if (image_dir / "rootfs.ext4").is_file():
            shutil.copyfile(image_dir / "rootfs.ext4", self.rootfs)
        else:
            subprocess.run(["zstd", "-dqf", str(image_dir / "rootfs.ext4.zst"), "-o", str(self.rootfs)], check=True)
        self.boots = 0
        self.log = None
        self.process = None
        self.master = self.slave = None

    def start(self) -> None:
        self.master, self.slave = pty.openpty()
        self.boots += 1
        self.log = self.work / f"boot{self.boots}.log"
        env = dict(os.environ, QEMU_UART=os.ttyname(self.slave), QEMU_FWCFG_DIR=str(self.work / "fwcfg"),
                   QEMU_ROOTFS=str(self.rootfs), IMAGE_DIR=str(self.image_dir))
        env.pop("BOOT_TIMEOUT", None)  # with BOOT_TIMEOUT run-qemu.sh is a check that stops at the login prompt
        with self.log.open("w") as journal:
            self.process = subprocess.Popen(["bash", str(stand.REPO / "yocto/run-qemu.sh")], env=env, stdout=journal,
                                            stderr=subprocess.STDOUT, start_new_session=True)
        stand.wait_for(lambda: "edge: reading frames from" in self.text(), BOOT_WAIT_S, "the guest's edge to open the UART")
        # QEMU holds the slave open from now on; the frames go to the master
        os.close(self.slave)
        self.slave = None

    def text(self) -> str:
        return self.log.read_text(errors="replace") if self.log is not None else ""

    def stop(self) -> None:
        if self.process is not None and self.process.poll() is None:
            time.sleep(8)
            os.killpg(self.process.pid, signal.SIGTERM)
            try:
                self.process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                os.killpg(self.process.pid, signal.SIGKILL)
                self.process.wait()
        for fd in (self.master, self.slave):
            if fd is not None:
                os.close(fd)
        self.master = self.slave = None


def require_state_line(conf: Path) -> None:
    if not any(line.startswith("state=") for line in conf.read_text().splitlines()):
        raise RuntimeError(f"{conf} has no state= line: lib.sh writes it only when STAND_EDGE_STATE is set (emulator/stand/lib.sh:205)")


def telemetry_wire(sequence: int) -> bytes:
    """E2E-01's telemetry frame with this sequence and the current time."""
    event = next(e for e in json.loads(SCENARIO.read_text())["events"] if e["action"] == "uart.send")
    return lmash_v1.encode(dict(event["message"]["fields"], sequence=sequence, timestamp=int(time.time())))


def send_telemetry(edge, store: SequenceStore, count: int) -> None:
    for _ in range(count):
        os.write(edge.master, framing.uart_frame(telemetry_wire(store.next())))


def telemetry_sequences(broker, root: str) -> list:
    """The sequence of each telemetry frame the broker saw, read from the LMash payload (little endian)."""
    sequences = []
    for line in broker.received_lines():
        parsed = stand.parse_received(line)
        if parsed is not None and parsed[0].startswith(f"{root}/telemetry/"):
            payload = bytes.fromhex(parsed[2])
            sequences.append(int.from_bytes(payload[stand.SEQUENCE_AT:stand.SEQUENCE_AT + 4], "little"))
    return sequences


def wait_telemetry(broker, root: str, count: int) -> list:
    # The config traffic is on the same subscription (root/#), so only the telemetry topic is counted.
    stand.wait_for(lambda: len(telemetry_sequences(broker, root)) >= count, 60, f"{count} telemetry frame(s) at the broker")
    sequences = telemetry_sequences(broker, root)
    if len(sequences) != count:
        raise RuntimeError(f"expected {count} telemetry frame(s) at the broker, got {sequences}")
    return sequences


def check_restart(broker, commander, edge, mode: str, topic: str, root: str, state: Path) -> None:
    exchange(commander, topic, make_request(2), "APPLIED", 2)
    print("PASS version 2 applied before the restart")
    store = SequenceStore(state)
    send_telemetry(edge, store, 2)
    before = wait_telemetry(broker, root, 2)
    print(f"PASS two telemetry frames before the restart, sequences {before}")
    # The retained version 2 would make the restarted edge answer APPLIED 2 by itself: remove it, so that only the
    # state file can still hold version 2 after the restart.
    commander.send(topic, b"")
    edge.stop()
    # host: edge.log is one file for all starts, so only what the new start writes counts; qemu: every boot has its own log
    mark = 0 if mode == "qemu" else len(edge.text())
    edge.start()
    if STATE_LOG not in edge.text()[mark:]:
        raise RuntimeError(f"edge did not log '{STATE_LOG}' after the restart")
    print("PASS edge restored version 2 from its state file")
    exchange(commander, topic, make_request(1), "ERROR", 2, "VERSION_CONFLICT")
    print("PASS after the restart version 1 is refused VERSION_CONFLICT (no retained request was left)")
    exchange(commander, topic, make_request(3), "APPLIED", 3)
    print("PASS version 3 applied after the restart")
    store = SequenceStore(state)
    send_telemetry(edge, store, 2)
    sequences = wait_telemetry(broker, root, 4)
    expected = [before[0] + offset for offset in range(4)]
    if sequences != expected:
        raise RuntimeError(f"telemetry sequences are not {expected} (the first two issued, then the next two): {sequences}")
    print(f"PASS sequence goes on across the restart: {sequences}")


def run(directory: Path, env: dict, mode: str, binary) -> None:
    root, device, sender = env["TOPIC_ROOT"].strip("/"), env["EDGE_SERIAL"], env["EDGE_DESTINATION"]
    os.environ["STAND_EDGE_STATE"] = str(directory / "edge-state.json") if mode == "host" else GUEST_STATE
    conf = directory / "edge.conf" if mode == "host" else directory / "fwcfg" / "edge.conf"
    topic, answer = request_topic(root, device, sender), reply_topic(root, sender, device)
    with stand.Broker(directory, env) as broker:
        require_state_line(conf)
        commander = Commander(broker, answer)
        if mode == "host":
            edge = Edge(binary, directory / "edge.conf", directory / "edge.log")
        else:
            edge = QemuEdge(directory, Path(os.environ["IMAGE_DIR"]))
        try:
            edge.start()
            check_restart(broker, commander, edge, mode, topic, root, directory / "sequence.state")
        finally:
            edge.stop()
            commander.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("edge", type=Path, nargs="?", help="the built edge binary (EDGE=host); ignored with EDGE=qemu")
    args = parser.parse_args()
    mode = os.environ.get("EDGE", "host")
    if mode not in MODES:
        raise SystemExit(f"EDGE must be host or qemu, not {mode!r}")
    if mode == "host" and args.edge is None:
        parser.error("EDGE=host needs the edge binary")
    if mode == "qemu" and not os.environ.get("IMAGE_DIR"):
        raise SystemExit("EDGE=qemu needs IMAGE_DIR=<dir with bzImage and rootfs.ext4[.zst]>")
    os.environ.update(STAND_BIND="127.0.0.1", EDGE=mode)
    env = stand.read_env(stand.REPO / "emulator/stand/stand.env")
    missing = [name for name in ("mosquitto", "mosquitto_sub", "mosquitto_pub", "openssl") if not stand.find_tool(name)]
    if missing:
        raise SystemExit("missing tools: " + ", ".join(missing))
    # under build/ so that CI uploads the logs of a red run (stand.yml, stand-report)
    work = stand.REPO / "build" / "stand-restart"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    work.chmod(0o755)
    run(work, env, mode, args.edge)
    print(f"PASS restart ({mode}): config version and sequence survived")


if __name__ == "__main__":
    main()
