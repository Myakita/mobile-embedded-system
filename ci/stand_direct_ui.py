"""Verify the Direct Wi-Fi to MQTT handoff in Room on a disposable Android AVD."""

import argparse
from contextlib import suppress
import json
import os
from pathlib import Path
import re
import socket
import sqlite3
import struct
import subprocess
import time
import xml.etree.ElementTree as ET

import stand

REPO = stand.REPO


def adb(*args, check=True):
    return subprocess.run(['adb', *args], capture_output=True, check=check, timeout=30).stdout


def ui_tree():
    for _ in range(4):
        dump = adb('exec-out', 'uiautomator', 'dump', '/dev/tty')
        match = re.search(rb'<\?xml.*?</hierarchy>', dump, re.DOTALL)
        if match:
            return ET.fromstring(match[0])
        time.sleep(0.5)
    raise stand.StandError('could not read the Android screen with uiautomator')


def wait_for_ui(label, attribute='text'):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        for node in ui_tree().iter('node'):
            if label.casefold() in node.get(attribute, '').casefold():
                return node
    raise stand.StandError(f'Android screen did not show {label!r}')


def tap(label, attribute='text'):
    node = wait_for_ui(label, attribute)
    left, top, right, bottom = map(int, re.findall(r'\d+', node.get('bounds')))
    adb('shell', 'input', 'tap', str((left + right) // 2), str((top + bottom) // 2))


def capture(out, name):
    (out / f'{name}.xml').write_bytes(ET.tostring(ui_tree(), encoding='utf-8'))
    (out / f'{name}.png').write_bytes(adb('exec-out', 'screencap', '-p'))


env = stand.read_env(REPO / 'emulator/stand/stand.env')
scenario = json.loads((REPO / 'tests/e2e/E2E-01-telemetry.json').read_text())
fixture = bytes.fromhex(scenario['events'][1]['message']['wireHex'])
serial, = struct.unpack_from('<Q', fixture, 13)

def sample(seq):
    data = bytearray(fixture)
    struct.pack_into('<II', data, 5, seq, int(fixed_time))
    return bytes(data)

fixed_time = time.time()

def framed(data):
    return struct.pack('!H', len(data)) + data

def logcat():
    return adb('logcat', '-d', '-s', 'DirectConnection:V', 'MqttTransport:V').decode()

def snapshot(out, stage, expected):
    folder = out / stage
    folder.mkdir(exist_ok=True)
    package = stand.PACKAGE
    for name in ('unit_monitor_db', 'unit_monitor_db-wal'):
        data = adb('exec-out', 'run-as', package, 'cat', 'databases/' + name,
                      check=(name == 'unit_monitor_db'))
        if data:
            (folder / name).write_bytes(data)
    with sqlite3.connect(folder / 'unit_monitor_db') as database:
        rows = database.execute('''
            SELECT sequence, count(*) FROM telemetry_records
            WHERE network_id = ? AND device_serial = ? GROUP BY sequence ORDER BY sequence
        ''', ('mesh-a', serial)).fetchall()
    assert rows == [(seq, 1) for seq in expected], rows
    print(f'{stage}: Room rows {rows}', flush=True)

def publish(broker, seq):
    root = env['TOPIC_ROOT']
    destination, = struct.unpack_from('<Q', fixture, 29)
    topic = f'{root}/telemetry/to/{destination:016X}/from/{serial:016X}'
    subprocess.run([stand.find_tool('mosquitto_pub'), '-h', '127.0.0.1', '-p', env['BROKER_PORT'],
                    '--cafile', str(broker.generated / 'certs/ca.crt'), '-u', env['EDGE_USER'],
                    '-P', env['EDGE_PASS'], '-t', topic, '-s'], input=sample(seq), check=True, timeout=10)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--android", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    serial_name = os.environ.get('ANDROID_SERIAL', '')
    if not re.fullmatch(r'emulator-\d+', serial_name):
        parser.error('set ANDROID_SERIAL to a disposable AVD (application data is reset)')
    os.environ.update(STAND_BIND='127.0.0.1', EDGE='host')
    out = args.out.resolve()
    directory = out / 'stand'
    directory.mkdir(parents=True)
    with socket.socket() as server, stand.Broker(directory, env, with_app=True) as broker:
        server.bind(('127.0.0.1', 0))
        server.listen(1)
        server.settimeout(35)
        port = server.getsockname()[1]
        with (broker.app_dir / 'broker.properties').open('a') as props:
            props.write(f'\ndirect_telemetry_port={port}\n')
        app = stand.Android(args.android.resolve(), directory)
        adb('reverse', '--no-rebind', f'tcp:{port}', f'tcp:{port}')
        try:
            app.start(broker)
            broker.processes[0].terminate()
            broker.processes[0].wait(timeout=8)
            assert not stand.port_open(int(env['BROKER_PORT']))
            tap(':id/textLinkStatus', 'resource-id')
            tap('Direct Wi-Fi (стенд)')
            with server.accept()[0] as edge:
                wait_for_ui('СВЯЗЬ: DIRECT WI-FI')
                capture(out, 'direct-wifi')
                first = framed(sample(471))
                for part in (first[:1], first[1:12], first[12:]):
                    edge.sendall(part)
                    time.sleep(0.10)
                edge.sendall(framed(sample(472)) + framed(sample(473)))
                stand.wait_for(lambda: all(f'seq={seq}' in '\n'.join(line for line in logcat().splitlines()
                               if 'Прямая телеметрия сохранена' in line) for seq in (471, 472, 473)),
                               25, 'three records through Direct Wi-Fi')
                snapshot(out, 'after-tcp', [471, 472, 473])
                (out / 'tcp-logcat.txt').write_text(logcat())
                broker.processes[0] = subprocess.Popen(
                    [stand.find_tool('mosquitto'), '-c', str(broker.generated / 'mosquitto.conf')],
                    stdout=broker.broker_log, stderr=subprocess.STDOUT)
                stand.wait_for(lambda: stand.port_open(int(env['BROKER_PORT'])), 15, 'TLS broker')
                adb('logcat', '-c')
                tap(':id/textLinkStatus', 'resource-id')
                tap('MQTT (стенд)')
                stand.wait_for(lambda: 'Подписка оформлена на' in logcat(), 35, 'MQTT subscription')
                publish(broker, 471)
                publish(broker, 474)
                stand.wait_for(lambda: 'дубликат пакета в БД' in logcat() and
                               'seq=474' in '\n'.join(line for line in logcat().splitlines()
                                                      if 'Телеметрия сохранена' in line),
                               25, 'database duplicate rejection and a fresh MQTT record')
                snapshot(out, 'after-mqtt', [471, 472, 473, 474])
                capture(out, 'mqtt-after-direct')
                print('PASS Direct Wi-Fi with broker off, MQTT restored, shared frame stored once', flush=True)
        finally:
            with suppress(subprocess.SubprocessError):
                (out / 'logcat.txt').write_text(logcat())
            with suppress(subprocess.SubprocessError):
                adb('reverse', '--remove', f'tcp:{port}', check=False)
            with suppress(subprocess.SubprocessError):
                adb('shell', 'am', 'force-stop', stand.PACKAGE, check=False)

if __name__ == '__main__':
    main()
