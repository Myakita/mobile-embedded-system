"""UART framing (K-1) and direct-channel length framing (K-5) for LMash v1.

Reference: protocol/spec/uart-framing-v1.md, protocol/spec/direct-v1.md,
protocol/vectors/uart/uart-framing-v1.json, protocol/vectors/direct/direct-v1.json.
"""

from __future__ import annotations

import struct

SOF = b"\xa5\x5a"
CRC_INIT = 0xFFFF
CRC_POLY = 0x1021
RESYNC_STEP = 1
PAYLOAD_SIZE = 54
FRAME_SIZE = 59
DIRECT_BODY = 92

PENDING = "PENDING"
NOT_SOF = "NOT_SOF"
BAD_LENGTH = "BAD_LENGTH"
BAD_CRC = "BAD_CRC"
OK = "OK"


def crc16(data: bytes) -> int:
    crc = CRC_INIT
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ CRC_POLY if crc & 0x8000 else crc << 1) & 0xFFFF
    return crc


def uart_frame(payload: bytes) -> bytes:
    body = bytes([len(payload)]) + payload
    return SOF + body + struct.pack("<H", crc16(body))


def _frame_verdict(stream: bytes, i: int) -> str:
    if len(stream) - i < 2:
        return PENDING
    if stream[i + 1] != SOF[1]:
        return NOT_SOF
    if len(stream) - i < 3:
        return PENDING
    if stream[i + 2] != PAYLOAD_SIZE:
        return BAD_LENGTH
    if len(stream) - i < FRAME_SIZE:
        return PENDING
    body = stream[i + 2:i + 2 + 1 + PAYLOAD_SIZE]
    (crc,) = struct.unpack("<H", stream[i + 2 + 1 + PAYLOAD_SIZE:i + FRAME_SIZE])
    return OK if crc16(body) == crc else BAD_CRC


def uart_deframe(stream: bytes) -> dict:
    payloads = []
    bad_crc = bad_length = discarded = pending = 0
    i = 0
    while i < len(stream):
        start = stream.find(SOF[:1], i)
        if start < 0:
            discarded += len(stream) - i
            break
        discarded += start - i
        i = start
        verdict = _frame_verdict(stream, i)
        if verdict == PENDING:
            pending = len(stream) - i
            break
        if verdict == OK:
            payloads.append(stream[i + 3:i + 3 + PAYLOAD_SIZE])
            i += FRAME_SIZE
            continue
        if verdict == BAD_LENGTH:
            bad_length += 1
        elif verdict == BAD_CRC:
            bad_crc += 1
        discarded += RESYNC_STEP
        i += RESYNC_STEP
    return {
        "payloads": payloads,
        "badCrc": bad_crc,
        "badLength": bad_length,
        "discardedBytes": discarded,
        "pendingBytes": pending,
    }


def uart_take(stream: bytes) -> tuple:
    """The first complete K-1 frame in a byte stream: (payload, bytes after the frame).

    (None, rest) when no frame is complete yet; rest keeps the part that may still become one, so the
    next chunk is appended to it. Garbage and bad frames in front are skipped the way uart_deframe does.
    """
    i = 0
    while i < len(stream):
        start = stream.find(SOF[:1], i)
        if start < 0:
            return None, b""
        i = start
        verdict = _frame_verdict(stream, i)
        if verdict == PENDING:
            return None, stream[i:]
        if verdict == OK:
            return stream[i + 3:i + 3 + PAYLOAD_SIZE], stream[i + FRAME_SIZE:]
        i += RESYNC_STEP
    return None, b""


def direct_frame(body: bytes) -> bytes:
    return struct.pack(">H", len(body)) + body


def direct_deframe(stream: bytes) -> dict:
    messages = []
    i = 0
    while len(stream) - i >= 2:
        (length,) = struct.unpack(">H", stream[i:i + 2])
        if length == PAYLOAD_SIZE:
            return {"messages": messages, "error": "PLAINTEXT_FORBIDDEN", "pendingBytes": 0}
        if length != DIRECT_BODY:
            return {"messages": messages, "error": "BAD_LENGTH", "pendingBytes": 0}
        if len(stream) - i - 2 < DIRECT_BODY:
            break
        messages.append(stream[i + 2:i + 2 + DIRECT_BODY])
        i += 2 + DIRECT_BODY
    return {"messages": messages, "error": None, "pendingBytes": len(stream) - i}
