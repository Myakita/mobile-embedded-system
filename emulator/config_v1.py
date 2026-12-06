"""Reference model of the config message (contract K-4) for emulator tests.

Spec: protocol/spec/config-v1.md. Vectors: protocol/vectors/config/config-v1.json.
Only the decision logic lives here: no MQTT topics, no storage, no device.
"""

from __future__ import annotations

import json
import re

MAX_BYTES = 1024
PERIOD_MIN = 5
PERIOD_MAX = 300
SF_MIN = 7
SF_MAX = 12
BW_VALUES = (125, 250, 500)
SSID_MAX = 32
APN_MAX = 64
MQTT_MAX = 128
VERSION_MIN = 1
VERSION_MAX = 4294967295

REQUIRED = ("id", "from", "to", "op", "version", "config")
SECTIONS = {
    "sensors": ("temp", "pulse", "press", "gnss", "imu", "period"),
    "lora": ("enable", "freq", "sf", "bw", "txPwr"),
    "wifi": ("enable", "ssid"),
    "lte": ("enable", "apn"),
    "mqtt": ("broker", "root", "path"),
}
TOP_KEYS = ("deviceSerial", "userId", "defaultDst", *SECTIONS)
SERIAL = re.compile(r"[0-9A-F]{16}")


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_text(value: object, limit: int) -> bool:
    return type(value) is str and len(value.encode("utf-8")) <= limit


def _serial(text: object) -> int | None:
    if type(text) is not str or SERIAL.fullmatch(text) is None:
        return None
    return int(text, 16)


def _parse(raw: bytes) -> dict | None:
    if len(raw) > MAX_BYTES:
        return None
    try:
        request = json.loads(raw.decode("utf-8"))
    except ValueError:
        return None
    if not isinstance(request, dict) or any(key not in request for key in REQUIRED):
        return None
    version = request["version"]
    if not _is_int(version) or not VERSION_MIN <= version <= VERSION_MAX:
        return None
    return request


def _shape_ok(config: object) -> bool:
    if not isinstance(config, dict) or set(config) != set(TOP_KEYS):
        return False
    for section, keys in SECTIONS.items():
        value = config[section]
        if not isinstance(value, dict) or set(value) != set(keys):
            return False
    return True


def _sensors_ok(sensors: dict) -> bool:
    flags = [value for key, value in sensors.items() if key != "period"]
    period = sensors["period"]
    return (
        all(_is_bool(flag) for flag in flags)
        and _is_int(period) and PERIOD_MIN <= period <= PERIOD_MAX
    )


def _lora_ok(lora: dict) -> bool:
    return (
        _is_bool(lora["enable"]) and _is_int(lora["freq"]) and _is_int(lora["txPwr"])
        and _is_int(lora["sf"]) and SF_MIN <= lora["sf"] <= SF_MAX
        and _is_int(lora["bw"]) and lora["bw"] in BW_VALUES
    )


def _net_ok(wifi: dict, lte: dict, mqtt: dict) -> bool:
    return (
        _is_bool(wifi["enable"]) and _is_text(wifi["ssid"], SSID_MAX)
        and _is_bool(lte["enable"]) and _is_text(lte["apn"], APN_MAX)
        and all(_is_text(value, MQTT_MAX) for value in mqtt.values())
    )


def _values_ok(config: dict, serial: int) -> bool:
    return (
        _is_int(config["deviceSerial"]) and config["deviceSerial"] == serial
        and _is_int(config["userId"]) and _is_int(config["defaultDst"])
        and _sensors_ok(config["sensors"]) and _lora_ok(config["lora"])
        and _net_ok(config["wifi"], config["lte"], config["mqtt"])
    )


def _reply(request: dict, status: str, version: int, error: str | None = None) -> dict:
    reply = {"id": request["id"], "status": status, "version": version}
    if error is not None:
        reply["error"] = error
    return reply


def apply(state: dict, raw: bytes) -> tuple[dict | None, dict]:
    """Handle one config message. Returns (reply or None, state after)."""
    request = _parse(raw)
    if request is None:
        return None, state
    applied = state["appliedVersion"]
    serial = state["deviceSerial"]
    if request["to"] != f"{serial:016X}" or _serial(request["from"]) not in state["admins"]:
        return _reply(request, "ERROR", applied, "DENIED"), state
    if state.get("storageFails", False):
        return _reply(request, "ERROR", applied, "STORAGE_ERROR"), state
    version = request["version"]
    if version < state["appliedVersion"]:
        return _reply(request, "ERROR", applied, "VERSION_CONFLICT"), state
    if version == applied:
        return _reply(request, "APPLIED", applied), state
    config = request["config"]
    if not (_shape_ok(config) and _values_ok(config, serial)):
        return _reply(request, "ERROR", applied, "INVALID"), state
    new_state = {**state, "appliedVersion": version, "config": config}
    return _reply(request, "APPLIED", version), new_state
