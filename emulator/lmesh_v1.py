"""Encode, decode and receive LMesh v1 packets described by protocol/spec/lmesh-v1.md (contract K-7).

Header is 41 bytes, little-endian. Payload follows the header (DATA: 54 or 92 bytes).
"""

from __future__ import annotations

import struct
from collections.abc import Collection


class LMeshError(ValueError):
    def __init__(self, code: str):
        super().__init__(code)
        self.code = code


HEADER = "<BBBBQQQQIB"
HEADER_SIZE = struct.calcsize(HEADER)
LMESH_VERSION = 1
TYPES = {"HELLO": 1, "DATA": 2, "ACK": 3}
TYPE_NAMES = {code: name for name, code in TYPES.items()}
BROADCAST = 0xFFFFFFFFFFFFFFFF
TTL_LAST_HOP = 1
ACK_DUPLICATES = True


def encode(fields: dict) -> bytes:
    kind = fields["type"]
    if kind not in TYPES:
        raise LMeshError("UNKNOWN_TYPE")
    payload = bytes.fromhex(fields["payloadHex"])
    header = struct.pack(
        HEADER,
        fields["version"], TYPES[kind], fields["flags"], fields["ttl"],
        fields["originId"], fields["destinationId"],
        fields["previousHop"], fields["nextHop"],
        fields["sequence"], len(payload),
    )
    return header + payload


def decode(packet: bytes) -> dict:
    if len(packet) < HEADER_SIZE:
        raise LMeshError("BAD_LENGTH")
    version, kind, flags, ttl, origin, destination, previous, nxt, sequence, length = (
        struct.unpack_from(HEADER, packet)
    )
    if len(packet) - HEADER_SIZE != length:
        raise LMeshError("BAD_LENGTH")
    if version != LMESH_VERSION:
        raise LMeshError("UNSUPPORTED_VERSION")
    if kind not in TYPE_NAMES:
        raise LMeshError("UNKNOWN_TYPE")
    return {
        "version": version,
        "type": TYPE_NAMES[kind],
        "flags": flags,
        "ttl": ttl,
        "originId": origin,
        "destinationId": destination,
        "previousHop": previous,
        "nextHop": nxt,
        "sequence": sequence,
        "payloadHex": packet[HEADER_SIZE:].hex(),
    }


def _ack(node: int, data: dict) -> bytes:
    return encode({
        "version": LMESH_VERSION,
        "type": "ACK",
        "flags": 0,
        "ttl": TTL_LAST_HOP,
        "originId": data["originId"],
        "destinationId": data["previousHop"],
        "previousHop": node,
        "nextHop": data["previousHop"],
        "sequence": data["sequence"],
        "payloadHex": "",
    })


def _copies(node: int, neighbors: list[int], data: dict) -> list[bytes]:
    copies = []
    for neighbor in neighbors:
        if neighbor == data["previousHop"]:
            continue
        copies.append(encode({
            **data,
            "ttl": data["ttl"] - 1,
            "previousHop": node,
            "nextHop": neighbor,
        }))
    return copies


def receive(node: int, neighbors: list[int], seen: Collection[tuple[int, int]], packet: bytes) -> dict:
    """Process one DATA packet at `node`. `seen` holds (originId, sequence) pairs; not modified here."""
    data = decode(packet)
    if data["previousHop"] not in neighbors:
        return {"result": "NOT_NEIGHBOR", "ack": None, "forward": []}
    if data["nextHop"] not in (node, BROADCAST):
        return {"result": "NOT_FOR_ME", "ack": None, "forward": []}
    ack = _ack(node, data)
    if (data["originId"], data["sequence"]) in seen:
        return {"result": "DUPLICATE", "ack": ack if ACK_DUPLICATES else None, "forward": []}
    if data["destinationId"] == node:
        return {"result": "DELIVER", "ack": ack, "forward": []}
    if data["ttl"] <= TTL_LAST_HOP:
        return {"result": "TTL_EXPIRED", "ack": ack, "forward": []}
    return {"result": "FORWARD", "ack": ack, "forward": _copies(node, neighbors, data)}
