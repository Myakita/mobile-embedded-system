"""Encrypted envelope around a 54-byte LMash v1 payload (contract K-2, protocol/spec/envelope-v1.md).

Layout: version(1) | keyId(8, little-endian) | IV length(1) | IV(12) | ciphertext | tag(16).
AAD is empty. A sealed LMash payload is 92 bytes.
"""

from __future__ import annotations

import struct

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM, ChaCha20Poly1305

VERSION = 0x01
KEY_ID_FORMAT = "<Q"
KEY_ID_SIZE = 8
IV_SIZE = 12
TAG_SIZE = 16
PREFIX_SIZE = 1 + KEY_ID_SIZE + 1

PROFILES = {
    "AES-128-GCM": AESGCM,
    "AES-256-GCM": AESGCM,
    "ChaCha20-Poly1305": ChaCha20Poly1305,
}


class EnvelopeError(ValueError):
    def __init__(self, code: str) -> None:
        super().__init__(code)
        self.code = code


def open_envelope(keys: dict, envelope: bytes) -> bytes:
    """Decrypt an envelope. keys = {keyId: (profile, key)}. Checks run in contract order (0)-(4)."""
    # (0) too short or wrong version byte
    if len(envelope) < PREFIX_SIZE or envelope[0] != VERSION:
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
        return cipher_cls(key).decrypt(iv, envelope[iv_end:], None)
    except InvalidTag as exc:
        raise EnvelopeError("AUTHENTICATION_FAILED") from exc


def seal(key_id: int, profile: str, key: bytes, iv: bytes, plaintext: bytes) -> bytes:
    """Build an envelope. The IV is supplied by the caller; in production it is 12 random bytes per message."""
    cipher_cls = PROFILES.get(profile)
    if cipher_cls is None:
        raise EnvelopeError("UNSUPPORTED_CRYPTO")
    if len(iv) != IV_SIZE:
        raise ValueError(f"iv: expected {IV_SIZE} bytes")
    prefix = bytes([VERSION]) + struct.pack(KEY_ID_FORMAT, key_id) + bytes([IV_SIZE])
    return prefix + iv + cipher_cls(key).encrypt(iv, plaintext, None)
