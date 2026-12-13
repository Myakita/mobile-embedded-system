#!/usr/bin/env python3
"""Manual acceptance R-10: telemetry and an order over the direct channel with the broker stopped (docs/acceptance/COMMANDS.md, «Р-10»).

edge starts with `direct=<bind>:<port>` and the network key of provision.properties, and with a broker address
that nothing listens on: it says `edge: broker not reachable: ...; direct channel only` and serves the direct port.
The app connects to it from the emulator as 10.0.2.2:<port>. This script plays the device side: every --interval
seconds it writes a telemetry frame into edge's UART (sequence from --sequence-state, so numbers do not repeat
between runs), prints edge's new log lines, and prints every order edge writes to the UART.

Needs python3 with `cryptography` (ci/stand_direct.py needs it too). `make docker-accept-direct` runs it in mes-dev
with the port published. Ctrl-C or SIGTERM stops edge and closes the pty.
"""

from __future__ import annotations

import argparse
import os
import select
import shutil
import signal
import time
from pathlib import Path

import stand
from stand_config import Edge
from stand_order import KEY_ID, PROFILE

# isort: split

import accept_inject
import framing
import stand_direct
from sequence_store import SequenceStore

DEFAULT_PORT = 9100
DEFAULT_BIND = "0.0.0.0"
DEFAULT_INTERVAL = 3.0
DEFAULT_SEQUENCE_STATE = stand.REPO / "build" / "accept-direct" / "sequence"
WORK_DIR = stand.REPO / "build" / "accept-direct"
PROFILES = ("AES-128-GCM", "AES-256-GCM", "ChaCha20-Poly1305")
KEY_BYTES = {"AES-128-GCM": 16}
KEY_BYTES_DEFAULT = 32
POLL_S = 0.2
START_S = 30
READ_CHUNK = 4096


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("edge", type=Path, help="the built edge binary")
    parser.add_argument("--provision", type=Path, required=True,
                        help="provision.properties of the enrolment (keyId, algorithm, keyHex)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT,
                        help="direct port edge listens on; the app enters 10.0.2.2:<port>")
    parser.add_argument("--bind", default=DEFAULT_BIND, help="address edge listens on for the direct channel")
    parser.add_argument("--interval", type=float, default=DEFAULT_INTERVAL, help="seconds between telemetry frames")
    parser.add_argument("--sequence-state", type=Path, default=DEFAULT_SEQUENCE_STATE,
                        help="file with the last sequence sent (default: build/accept-direct/sequence)")
    return parser


def profile_of(algorithm: str) -> str:
    """edge's profile name for the `algorithm` of provision.properties (AES_256_GCM -> AES-256-GCM); PROFILE if absent."""
    if not algorithm:
        return PROFILE
    profile = algorithm.replace("_", "-")
    if profile not in PROFILES:
        raise SystemExit(f"algorithm {algorithm} в provision.properties не из списка: {', '.join(PROFILES)}")
    return profile


def provision_key(path: Path) -> tuple:
    """(keyId, profile, keyHex) of the network key; keyId and profile fall back to the stand's KEY_ID and PROFILE."""
    if not path.is_file():
        raise SystemExit(f"нет файла {path}: скопируйте provision.properties регистрации (docs/acceptance/COMMANDS.md, «Р-10»)")
    props = accept_inject.read_properties(path)
    key_hex = props.get("keyHex", "")
    if not key_hex:
        raise SystemExit(f"в {path} нет keyHex: без ключа сети edge не принимает прямой канал")
    key_id = props.get("keyId", str(KEY_ID))
    if not key_id.isdigit():
        raise SystemExit(f"keyId в {path} не число: {key_id}")
    profile = profile_of(props.get("algorithm", ""))
    try:
        key = bytes.fromhex(key_hex)
    except ValueError:
        raise SystemExit(f"keyHex в {path} не hex") from None
    size = KEY_BYTES.get(profile, KEY_BYTES_DEFAULT)
    if len(key) != size:
        raise SystemExit(f"keyHex в {path}: {len(key)} байт, для {profile} нужно {size}")
    return int(key_id), profile, key.hex()


def app_address(port: int) -> str:
    """What the app enters in «Прямое Wi-Fi (устройство)»: the host as the emulator sees it, and the direct port."""
    return f"{stand.EMULATOR_HOST}:{port}"


def closed_stand_env(stand_env: Path, broker_port: int) -> str:
    """A STAND_ENV file that sources stand.env and then moves BROKER_PORT. lib.sh assigns stand.env's values over
    the environment, so an environment override would be lost; this file copies no credential."""
    return f'. "{stand_env}"\nBROKER_PORT={broker_port}\n'


def configure(edge_bin: Path, key_setting: str, bind: str, port: int) -> Edge:
    """edge.conf with `direct=` and the key, and no broker: the stand's own lib.sh writes it, with BROKER_PORT on a
    port nothing listens on, so edge starts without the broker."""
    generated = WORK_DIR / "generated"
    shutil.rmtree(generated, ignore_errors=True)
    WORK_DIR.mkdir(parents=True, exist_ok=True)
    env_file = WORK_DIR / "stand-closed.env"
    env_file.write_text(closed_stand_env(stand.REPO / "emulator" / "stand" / "stand.env", stand_direct.free_port()))
    os.environ.update(STAND_ENV=str(env_file), STAND_EDGE_KEY=key_setting, STAND_EDGE_DIRECT=f"{bind}:{port}")
    stand.bash(f'stand_generate "{generated}" "{generated}"')
    conf, log = WORK_DIR / "edge.conf", WORK_DIR / "edge.log"
    stand.bash(f'stand_edge_conf "{conf}" 127.0.0.1 "{generated}/certs/ca.crt"')
    log.write_text("")
    return Edge(edge_bin, conf, log)


def complete_lines(text: str, offset: int) -> tuple:
    """The whole lines of `text` after `offset`, and the offset after the last of them (a line still being written waits)."""
    end = text.rfind("\n") + 1
    if end <= offset:
        return [], offset
    return text[offset:end].splitlines(), end


def take_orders(buffer: bytes) -> tuple:
    """Every complete K-1 payload in `buffer` (orders edge wrote to the UART), and the bytes of an unfinished frame."""
    orders = []
    while True:
        payload, buffer = framing.uart_take(buffer)
        if payload is None:
            return orders, buffer
        orders.append(payload)


class Device:
    """Edge's UART as the device side: telemetry frames out, the orders edge writes in, edge's log lines."""

    def __init__(self, edge: Edge, sequences: SequenceStore) -> None:
        self.edge, self.sequences = edge, sequences
        self.log_offset = 0
        self.uart_buffer = b""

    def send_telemetry(self) -> None:
        frame = stand_direct.next_frame(self.sequences)
        stand_direct.write_uart(self.edge, frame)
        print(f"телеметрия в UART: sequence {stand_direct.sequence_of(frame)}", flush=True)

    def show_log(self) -> None:
        lines, self.log_offset = complete_lines(self.edge.text(), self.log_offset)
        for line in lines:
            print(line, flush=True)

    def show_orders(self) -> None:
        orders, self.uart_buffer = take_orders(self.uart_buffer)
        for order in orders:
            print(f"приказ дошёл до UART: {order.hex()}", flush=True)

    def pump(self, seconds: float) -> None:
        """For `seconds`: prints edge's new log lines and the orders it writes to the UART as they come."""
        deadline = time.monotonic() + seconds
        while True:
            self.show_log()
            self.show_orders()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return
            ready, _, _ = select.select([self.edge.master], [], [], min(POLL_S, remaining))
            if ready:
                try:
                    self.uart_buffer += os.read(self.edge.master, READ_CHUNK)
                except OSError:
                    raise SystemExit("UART закрыт: edge остановился") from None


def run(device: Device, port: int, interval: float) -> None:
    device.edge.start()
    stand.wait_for(lambda: "edge: direct listening on" in device.edge.text(), START_S, "edge to listen on the direct port")
    device.show_log()
    print(f"В приложении (бейдж связи → «Прямое Wi-Fi (устройство)») введите {app_address(port)}", flush=True)
    print(f"Телеметрия каждые {interval:g} с. Ctrl-C останавливает edge.", flush=True)
    while True:
        code = device.edge.process.poll()
        if code is not None:
            raise SystemExit(f"edge остановился с кодом {code}; строки журнала выше")
        device.send_telemetry()
        device.pump(interval)


def stop_on_sigterm(_signum, _frame) -> None:
    raise SystemExit(0)


def main(argv=None) -> None:
    args = build_parser().parse_args(argv)
    edge_bin = args.edge.resolve()
    if not edge_bin.is_file():
        raise SystemExit(f"нет бинарника edge: {edge_bin} (make build, или make docker-accept-direct)")
    key_id, profile, key_hex = provision_key(args.provision.resolve())
    try:
        edge = configure(edge_bin, f"{key_id}:{profile}:{key_hex}", args.bind, args.port)
    except stand.StandError as exc:
        raise SystemExit(str(exc)) from None
    signal.signal(signal.SIGTERM, stop_on_sigterm)
    device = Device(edge, SequenceStore(args.sequence_state))
    try:
        run(device, args.port, args.interval)
    except KeyboardInterrupt:
        pass
    except stand.StandError as exc:
        raise SystemExit(str(exc)) from None
    finally:
        edge.stop()


if __name__ == "__main__":
    main()
