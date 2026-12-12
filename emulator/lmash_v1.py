"""Encode the 54-byte LMash v1 payload described by protocol/spec/lmash-v1.md."""

from __future__ import annotations

import struct


class ProtocolError(ValueError):
    pass


HEADER = (
    ("version", "B"), ("messageType", "B"), ("commandType", "B"),
    ("flags", "B"), ("ttl", "B"), ("sequence", "I"),
    ("timestamp", "I"), ("deviceSerial", "Q"), ("userId", "Q"),
    ("destinationId", "Q"),
)
TELEMETRY = (
    ("temperatureX100", "h"), ("pulseBpm", "H"), ("pressureSys", "B"),
    ("pressureDia", "B"), ("latitudeE7", "i"), ("longitudeE7", "i"),
    ("headingCdeg", "H"), ("positionQuality", "B"),
)
MESSAGE_TYPES = {"TELEMETRY": 0, "COMMAND": 1}
COMMAND_TYPES = {"NONE": 0, "CHECK_IN": 1, "HOLD": 2, "RETURN": 3, "WIPE": 4}

# flags: 0x80 marks the answer to CHECK_IN, 0x40 an ACK (a TELEMETRY with commandType NONE).
FLAG_ACK = 0x40
FLAG_CHECK_IN_RESPONSE = 0x80
ACK_ACCEPTED, ACK_REJECTED, ACK_RECEIVED = 0, 1, 2
# A COMMAND keeps its telemetry area zero except these two: they carry the target of HOLD (a point) and
# the 64-bit wipeToken of WIPE (low half in latitudeE7, high half in longitudeE7).
COMMAND_PAYLOAD = ("latitudeE7", "longitudeE7")


def _integer(value: object, name: str, fmt: str) -> int:
    if type(value) is not int:
        raise ProtocolError(f"{name}: expected an integer")
    bits = struct.calcsize(fmt) * 8
    low = -(1 << (bits - 1)) if fmt in "hi" else 0
    high = (1 << (bits - 1)) - 1 if fmt in "hi" else (1 << bits) - 1
    if not low <= value <= high:
        raise ProtocolError(f"{name}: outside {bits}-bit range")
    return value


def encode(fields: object) -> bytes:
    if not isinstance(fields, dict):
        raise ProtocolError("fields: expected an object")
    kind = fields.get("messageType")
    if kind not in MESSAGE_TYPES:
        raise ProtocolError("messageType: expected TELEMETRY or COMMAND")
    command = fields.get("commandType")
    if command not in COMMAND_TYPES:
        raise ProtocolError("commandType: unknown command")
    if kind == "TELEMETRY" and command != "NONE":
        raise ProtocolError("TELEMETRY requires commandType NONE")
    if kind == "COMMAND" and command == "NONE":
        raise ProtocolError("COMMAND requires a commandType")
    allowed = {name for name, _ in HEADER + TELEMETRY}
    unknown = set(fields) - allowed
    if unknown:
        raise ProtocolError(f"fields: unknown keys: {', '.join(sorted(unknown))}")
    required = {name for name, _ in HEADER}
    if kind == "TELEMETRY":
        required.update(name for name, _ in TELEMETRY)
    missing = required - set(fields)
    if missing:
        raise ProtocolError(f"fields: missing keys: {', '.join(sorted(missing))}")
    if fields["version"] != 1:
        raise ProtocolError("version: expected 1")
    values = dict(fields)
    values["messageType"] = MESSAGE_TYPES[kind]
    values["commandType"] = COMMAND_TYPES[command]
    if kind == "COMMAND":
        for name, _ in TELEMETRY:
            if name in COMMAND_PAYLOAD:
                values[name] = fields.get(name, 0)
                continue
            if fields.get(name, 0) != 0:
                raise ProtocolError(f"{name}: COMMAND telemetry bytes must be zero")
            values[name] = 0
    layout = HEADER + TELEMETRY
    numbers = [_integer(values[name], name, fmt) for name, fmt in layout]
    return struct.pack("<" + "".join(fmt for _, fmt in layout), *numbers)


def from_json(document: object) -> bytes:
    """Accept protocol vector JSON or a plain v1 fields object."""
    if not isinstance(document, dict):
        raise ProtocolError("message: expected an object")
    if "fields" not in document:
        return encode(document)
    unknown = set(document) - {"name", "payloadSize", "wireHex", "fields"}
    if unknown:
        raise ProtocolError(f"message: unknown keys: {', '.join(sorted(unknown))}")
    wire = encode(document["fields"])
    if "payloadSize" in document and document["payloadSize"] != len(wire):
        raise ProtocolError("payloadSize: expected 54")
    if "wireHex" in document:
        if not isinstance(document["wireHex"], str) or document["wireHex"].lower() != wire.hex():
            raise ProtocolError("wireHex: differs from encoded fields")
    return wire


def _signed32(value: int) -> int:
    return value - (1 << 32) if value >= 1 << 31 else value


def wipe_token_fields(token: int) -> dict:
    """latitudeE7 and longitudeE7 of a WIPE command for a 64-bit wipeToken (low half, high half)."""
    if type(token) is not int or not 0 <= token < 1 << 64:
        raise ProtocolError("wipeToken: outside 64-bit range")
    return {"latitudeE7": _signed32(token & 0xFFFFFFFF), "longitudeE7": _signed32(token >> 32)}


def ack_fields(*, sequence: int, timestamp: int, device_serial: int, user_id: int, destination_id: int,
               acked_sequence: int, result: int, ttl: int = 4) -> dict:
    """Fields of an ACK (lmash-v1.md, "Подтверждение приказа"): a TELEMETRY with flag 0x40 whose
    latitudeE7 reads as the acknowledged sequence and longitudeE7 as the result, both unsigned 32-bit."""
    for name, value in (("ackedSequence", acked_sequence), ("result", result)):
        if type(value) is not int or not 0 <= value <= SEQUENCE_MAX:
            raise ProtocolError(f"{name}: outside unsigned 32-bit range")
    fields = {
        "version": 1, "messageType": "TELEMETRY", "commandType": "NONE", "flags": FLAG_ACK, "ttl": ttl,
        "sequence": sequence, "timestamp": timestamp, "deviceSerial": device_serial, "userId": user_id,
        "destinationId": destination_id, "temperatureX100": 0, "pulseBpm": 0, "pressureSys": 0,
        "pressureDia": 0, "latitudeE7": _signed32(acked_sequence), "longitudeE7": _signed32(result),
        "headingCdeg": 0, "positionQuality": 0,
    }
    return fields


def read_ack(wire: bytes) -> dict | None:
    """ackedSequence and ackResult of an ACK frame, None when `wire` is not one (not 54 bytes, not a
    TELEMETRY, flag 0x40 clear)."""
    if len(wire) != _WIRE_SIZE or wire[1] != 0 or not wire[3] & FLAG_ACK:
        return None
    acked, result = struct.unpack_from("<II", wire, 43)
    return {"ackedSequence": acked, "ackResult": result}


LMASH_VERSION = 1
SEQUENCE_MAX = 0xFFFFFFFF
_WIRE_SIZE = struct.calcsize("<" + "".join(fmt for _, fmt in HEADER + TELEMETRY))
_MAX_MESSAGE_TYPE = max(MESSAGE_TYPES.values())


def wire_error(wire: bytes) -> str | None:
    """Return the LMash error class for a received payload, or None if it passes the checks.

    Order is fixed by protocol/spec/lmash-v1.md: length, version, messageType.
    """
    if len(wire) != _WIRE_SIZE:
        return "BAD_LENGTH"
    if wire[0] != LMASH_VERSION:
        return "UNSUPPORTED_VERSION"
    if wire[1] > _MAX_MESSAGE_TYPE:
        return "UNKNOWN_MESSAGE_TYPE"
    return None


def next_sequence(stored: object) -> int:
    """Return the sequence for the next message; stored is the last issued value, None if none."""
    if stored is None:
        return 1
    if type(stored) is not int or not 0 <= stored <= SEQUENCE_MAX:
        raise ProtocolError("SEQUENCE_STORE_ERROR")
    if stored == SEQUENCE_MAX:
        raise ProtocolError("SEQUENCE_EXHAUSTED")
    return stored + 1
