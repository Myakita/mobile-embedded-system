"""File-backed store of the last issued LMash sequence (protocol/spec/lmash-v1.md, "Номер sequence").

The value is written before the message is sent: next() persists the new value, then returns it.
A state file that cannot be read or does not hold an integer is never overwritten (SEQUENCE_STORE_ERROR).
"""

import os
import tempfile
from pathlib import Path

import lmash_v1


class SequenceStore:
    def __init__(self, path):
        self.path = Path(path)

    def next(self) -> int:
        value = lmash_v1.next_sequence(self._read())
        self._write(value)
        return value

    def _read(self):
        try:
            text = self.path.read_text(encoding="utf-8")
        except FileNotFoundError:
            return None
        except OSError as exc:
            raise lmash_v1.ProtocolError("SEQUENCE_STORE_ERROR") from exc
        try:
            return int(text.strip())
        except ValueError as exc:
            raise lmash_v1.ProtocolError("SEQUENCE_STORE_ERROR") from exc

    def _write(self, value: int) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp_name = tempfile.mkstemp(dir=self.path.parent, prefix=self.path.name + ".", suffix=".tmp")
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as tmp:
                tmp.write(f"{value}\n")
                tmp.flush()
                os.fsync(tmp.fileno())
            os.replace(tmp_name, self.path)
        except BaseException:
            if os.path.exists(tmp_name):
                os.unlink(tmp_name)
            raise
