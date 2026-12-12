"""Encrypted envelope around a 54-byte LMash v1 payload (contract K-2, protocol/spec/envelope-v1.md).

Layout: flag(1) | keyId(8, little-endian) | IV length(1) | IV(12) | ciphertext | tag(16).
Flag 0x01 has an empty AAD. Flag 0x03 binds the topic: AAD = envelope bytes 0..9 followed by the topic
tail ("<message_type>/to/<DEST16>/from/<SRC16>", the last five levels of the topic). A sealed LMash payload
is 92 bytes either way.
"""

from __future__ import annotations

import struct

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM, ChaCha20Poly1305

VERSION = 0x01
VERSION_AAD = 0x03
FLAGS = (VERSION, VERSION_AAD)
KEY_ID_FORMAT = "<Q"
KEY_ID_SIZE = 8
IV_SIZE = 12
TAG_SIZE = 16
PREFIX_SIZE = 1 + KEY_ID_SIZE + 1
TAIL_LEVELS = 5

PROFILES = {
    "AES-128-GCM": AESGCM,
    "AES-256-GCM": AESGCM,
    "ChaCha20-Poly1305": ChaCha20Poly1305,
}


class EnvelopeError(ValueError):
    def __init__(self, code: str) -> None:
        super().__init__(code)
        self.code = code


def topic_tail(topic: str) -> str:
    """The last five levels of a topic, "<type>/to/<id>/from/<id>"; "" if it has another shape."""
    levels = topic.split("/")
    if len(levels) < TAIL_LEVELS or levels[-4] != "to" or levels[-2] != "from":
        return ""
    tail = levels[-TAIL_LEVELS:]
    return "/".join(tail) if all(tail) else ""


def _aad(prefix: bytes, tail: str | None) -> bytes | None:
    """AAD of an envelope whose first ten bytes are `prefix`: none for flag 0x01."""
    if prefix[0] != VERSION_AAD:
        return None
    return prefix[:PREFIX_SIZE] + (tail or "").encode("utf-8")


def open_envelope(keys: dict, envelope: bytes, topic_tail: str | None = None) -> bytes:
    """Decrypt an envelope. keys = {keyId: (profile, key)}. Checks run in contract order (0)-(4).

    `topic_tail` is the tail of the topic the message came on; only a flag 0x03 envelope uses it.
    """
    # (0) too short or a flag this version does not know
    if len(envelope) < PREFIX_SIZE or envelope[0] not in FLAGS:
        raise EnvelopeError("DECRYPTION_FAILED")
    # (1) no profile for keyId
    (key_id,) = struct.unpack_from(KEY_ID_FORMAT, envelope, 1)
    if key_id not in keys:
        raise EnvelopeError("UNKNOWN_KEY")
    profile, key = keys[key_id]
    # (2) profile unknown
    cipher_cls = PROFILES.get(profile)
    if cipher_cls is None:
        raise EnvelopeError("UNSUPPORTED_CRYPTO")
    # (3) IV length other than 12, or fewer than 16 bytes after the IV
    iv_end = PREFIX_SIZE + IV_SIZE
    if envelope[PREFIX_SIZE - 1] != IV_SIZE or len(envelope) < iv_end + TAG_SIZE:
        raise EnvelopeError("DECRYPTION_FAILED")
    iv = envelope[PREFIX_SIZE:iv_end]
    # (4) tag does not match
    try:
        return cipher_cls(key).decrypt(iv, envelope[iv_end:], _aad(envelope, topic_tail))
    except InvalidTag as exc:
        raise EnvelopeError("AUTHENTICATION_FAILED") from exc


def _build(flag: int, key_id: int, profile: str, key: bytes, iv: bytes, plaintext: bytes,
           aad_tail: str | None, aad: bytes | None) -> bytes:
    cipher_cls = PROFILES.get(profile)
    if cipher_cls is None:
        raise EnvelopeError("UNSUPPORTED_CRYPTO")
    if len(iv) != IV_SIZE:
        raise ValueError(f"iv: expected {IV_SIZE} bytes")
    prefix = bytes([flag]) + struct.pack(KEY_ID_FORMAT, key_id) + bytes([IV_SIZE])
    if flag == VERSION_AAD:
        aad = _aad(prefix, aad_tail)
    return prefix + iv + cipher_cls(key).encrypt(iv, plaintext, aad)


def seal(key_id: int, profile: str, key: bytes, iv: bytes, plaintext: bytes, aad: bytes | None = None) -> bytes:
    """Build a flag 0x01 envelope. The IV is supplied by the caller; in production it is 12 random bytes
    per message. `aad` (None: empty, as the contract says) is extra data for the cipher only: a receiver
    of flag 0x01 uses an empty AAD, so a non-empty one is for building negative cases."""
    return _build(VERSION, key_id, profile, key, iv, plaintext, None, aad)


def seal_aad(key_id: int, profile: str, key: bytes, iv: bytes, plaintext: bytes, topic_tail: str) -> bytes:
    """Build a flag 0x03 envelope bound to `topic_tail` (see topic_tail())."""
    return _build(VERSION_AAD, key_id, profile, key, iv, plaintext, topic_tail, None)
