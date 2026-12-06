"""Simulated bench thermometer. Requires paho-mqtt 2.x and a generated stand directory."""
import argparse
import json
import os
import sqlite3
import time
import uuid
from pathlib import Path

import paho.mqtt.client as mqtt

ROOT = "bench/temperature/"


def apply(db, request):
    request_id = str(uuid.UUID(request["id"]))
    op = request["op"]
    version, period, returned = db.execute("SELECT * FROM sensor").fetchone()
    status = "applied"
    if request.get("to") != "temperature" or request.get("from") != "bench-app":
        status = "denied"
    elif op == "RETURN" and set(request) == {"id", "from", "to", "op"}:
        # RETURN only sets the local simulated instrument to its rest state.
        if returned:
            status = "already returned"
        else:
            db.execute("UPDATE sensor SET returned=1")
    elif op == "period" and set(request) == {"id", "from", "to", "op", "version", "seconds"}:
        v, sec = request["version"], request["seconds"]
        if type(v) != int or type(sec) != int or not 5 <= sec <= 300:
            status = "invalid"
        elif v == version and sec == period:
            pass  # Lost ACK, same configuration.
        elif v != version + 1:
            status = "version conflict"
        else:
            db.execute("UPDATE sensor SET version=?, period=?", (v, sec))
    elif op != "status" or set(request) != {"id", "from", "to", "op"}:
        status = "unsupported"
    version, period, returned = db.execute("SELECT * FROM sensor").fetchone()
    return dict(id=request_id, status=status, version=version, seconds=period, returned=bool(returned))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("edge_conf", type=Path)
    parser.add_argument("database", type=Path)
    parser.add_argument("--sample-key", type=Path, help="32-byte AES key for encrypted bench samples")
    args = parser.parse_args()
    encryptor = None
    if args.sample_key is not None:
        from cryptography.hazmat.primitives.ciphers.aead import AESGCM

        key = args.sample_key.read_bytes()
        if len(key) != 32:
            parser.error("--sample-key must contain exactly 32 raw bytes")
        encryptor = AESGCM(key)
    cfg = dict(line.split("=", 1) for line in args.edge_conf.read_text().splitlines() if "=" in line)
    db = sqlite3.connect(args.database)
    with db:
        db.execute("CREATE TABLE IF NOT EXISTS sensor(version INTEGER, period INTEGER, returned INTEGER)")
        db.execute("INSERT INTO sensor SELECT 0,5,0 WHERE NOT EXISTS (SELECT 1 FROM sensor)")
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="bench-thermometer")
    client.username_pw_set(cfg["user"], cfg["password"])
    client.tls_set(cfg["cafile"])

    def connected(client, userdata, flags, reason, properties):
        if not reason.is_failure:
            client.subscribe(ROOT + "request", qos=1)

    def receive(client, userdata, message):
        if message.retain or len(message.payload) > 1024:
            return
        try:
            with db:
                reply = apply(db, json.loads(message.payload))
        except (ValueError, KeyError, TypeError, AttributeError):
            return
        client.publish(ROOT + "reply", json.dumps(reply), qos=1)

    client.on_connect = connected
    client.on_message = receive
    client.connect(cfg["host"], int(cfg["port"]))
    last = time.monotonic()
    while True:
        if client.loop(timeout=0.25) != mqtt.MQTT_ERR_SUCCESS:
            time.sleep(1)
            try:
                client.reconnect()
            except OSError:
                continue
        period, = db.execute("SELECT period FROM sensor").fetchone()
        if time.monotonic() - last >= period:
            payload = json.dumps({"celsius": 21.5, "time": time.time()}).encode("utf-8")
            if encryptor is not None:
                nonce = os.urandom(12)
                topic = "sample-encrypted"
                payload = nonce + encryptor.encrypt(nonce, payload, (ROOT + topic).encode("ascii"))
            else:
                topic = "sample"
            client.publish(ROOT + topic, payload)
            last = time.monotonic()


if __name__ == "__main__":
    main()
