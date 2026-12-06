"""Choose the active IP path for one MQTT session (K-8, protocol/vectors/ip-paths/ip-paths-v1.json)."""

from __future__ import annotations

ALL_PATHS_DOWN = "ALL_PATHS_DOWN"
STAY_ON_WORKING_PATH = True


def select(paths: list[str], events: list[tuple[str, str]]) -> list[str]:
    """Return the active path (or ALL_PATHS_DOWN) after each ("down"|"up", path) event."""
    down: set[str] = set()
    current = paths[0] if paths else None
    result = []
    for action, path in events:
        if action not in ("down", "up") or path not in paths:
            raise ValueError(f"bad ip-path event: {action!r}, {path!r}")
        if action == "down":
            down.add(path)
        else:
            down.discard(path)
        if current is None or current in down or not STAY_ON_WORKING_PATH:
            current = next((p for p in paths if p not in down), None)
        result.append(current if current is not None else ALL_PATHS_DOWN)
    return result
