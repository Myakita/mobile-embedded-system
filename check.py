#!/usr/bin/env python3
"""Boot the thermometer VM and verify messages received by a real MQTT subscriber."""

import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parent
TOPIC = "lab/thermometer/temperature"
TIMEOUT = 45


def stop_child(process):
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        process.wait()


def start_child(stack, command, stdout, stderr=None, env=None):
    output = stack.enter_context(stdout.open("wb"))
    errors = stack.enter_context(stderr.open("wb")) if stderr else subprocess.STDOUT
    process = subprocess.Popen(
        command, stdin=subprocess.DEVNULL, stdout=output, stderr=errors,
        start_new_session=True, env=env,
    )
    stack.callback(stop_child, process)
    return process


def await_log(process, log, marker):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"Process exited with code {process.returncode}. See {log.name}.")
        if marker in log.read_text(errors="replace"):
            return
        time.sleep(0.05)
    raise RuntimeError(f"Timed out waiting for {marker!r} in {log.name}.")


def find_broker():
    broker = shutil.which("mosquitto")
    if broker:
        return broker
    homebrew = Path("/opt/homebrew/sbin/mosquitto")
    if homebrew.is_file():
        return str(homebrew)
    raise RuntimeError("Missing mosquitto. Install it or add its sbin directory to PATH.")


def check(logs):
    broker_binary = find_broker()
    for command in ("qemu-system-x86_64", "mosquitto_sub", "nc"):
        if not shutil.which(command):
            raise RuntimeError(f"Missing command on PATH: {command}")
    for file in ("vmlinuz", "initramfs.cpio.gz"):
        if not (ROOT / "vm" / file).is_file():
            raise RuntimeError(f"Missing vm/{file}. Use the VM files supplied with the release.")

    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]

    config = logs / "mosquitto.conf"
    config.write_text(
        f"listener {port} 127.0.0.1\nallow_anonymous true\npersistence false\nlog_dest stdout\n"
    )
    broker_log = logs / "broker.log"
    messages = logs / "received.txt"
    serial = logs / "guest.log"
    with ExitStack() as stack:
        broker = start_child(stack, [broker_binary, "-c", str(config), "-v"], broker_log)
        await_log(broker, broker_log, "running")
        subscriber = start_child(
            stack,
            ["mosquitto_sub", "-h", "127.0.0.1", "-p", str(port),
             "-t", TOPIC, "-q", "1", "-i", "thermometer-reader",
             "-F", "%t %q %p", "-C", "3", "-W", str(TIMEOUT)],
            messages, logs / "subscriber.log", env={**os.environ, "XDG_CONFIG_HOME": str(logs)},
        )
        await_log(subscriber, broker_log, "Sending SUBACK to thermometer-reader")
        vm = start_child(
            stack,
            ["qemu-system-x86_64", "-machine", "q35,accel=tcg", "-m", "192M",
             "-nodefaults", "-display", "none", "-monitor", "none", "-serial", "stdio",
             "-no-reboot", "-kernel", str(ROOT / "vm/vmlinuz"),
             "-initrd", str(ROOT / "vm/initramfs.cpio.gz"),
             "-append", "console=ttyS0 quiet rdinit=/init",
             "-device", "virtio-net-pci,netdev=mqtt",
             "-netdev", f"user,id=mqtt,restrict=on,guestfwd=tcp:10.0.2.100:1883-cmd:nc 127.0.0.1 {port}"],
            serial,
        )
        if vm.wait(timeout=TIMEOUT) or "THERMOMETER_GUEST_OK" not in serial.read_text(errors="replace"):
            raise RuntimeError("The QEMU guest did not confirm delivery. See guest.log.")
        if subscriber.wait(timeout=5):
            raise RuntimeError("The MQTT subscriber did not receive all three messages.")

    expected = [
        f"{TOPIC} 1 {sample}"
        for sample in (ROOT / "guest/samples.jsonl").read_text().splitlines()
    ]
    actual = messages.read_text().splitlines()
    if actual != expected:
        raise RuntimeError(f"Unexpected MQTT messages.\nExpected: {expected!r}\nReceived: {actual!r}")
    print(messages.read_text(), end="")
    print("PASS: QEMU guest -> local MQTT broker -> host subscriber (3 messages, QoS 1)")


def interrupt(_number, _frame):
    raise KeyboardInterrupt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--logs", type=Path, help="new directory for the verification logs")
    args = parser.parse_args()
    try:
        if args.logs:
            logs = args.logs.resolve()
            logs.mkdir()
        else:
            logs = Path(tempfile.mkdtemp(prefix="thermometer-qemu-"))
        print(f"Logs: {logs}", flush=True)
        signal.signal(signal.SIGTERM, interrupt)
        check(logs)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("Interrupted.", file=sys.stderr)
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
