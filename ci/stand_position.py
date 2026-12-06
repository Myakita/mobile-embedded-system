"""Replay a synthetic trajectory through the native edge position benchmark."""

import argparse
from pathlib import Path
import math
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("edge", type=Path)
    args = parser.parse_args()
    fixture = Path(__file__).resolve().parents[1] / "tests/position/bench-trajectory.txt"
    result = subprocess.run(
        [str(args.edge.resolve()), "--bench-replay-position", str(fixture)],
        check=True, capture_output=True, text=True, timeout=10,
    )
    print(result.stdout, end="")
    lines = result.stdout.splitlines()
    expected = [
        (0, "GNSS", 10.0, 20.0, 0),
        (1, "IMU", 10.000009, 20.0, 0),
        (2, "IMU", 10.000015, 20.000006, 90),
        (3, "IMU", 10.000015, 20.000016, 90),
        (4, "UNKNOWN"),
        (5, "GNSS", 10.0001, 20.0002, 180),
    ]
    if len(lines) != len(expected):
        raise SystemExit(f"expected {len(expected)} fixes, got {len(lines)}")
    for line, row in zip(lines, expected):
        elapsed, quality, *position = line.split()
        if (float(elapsed), quality) != row[:2] or len(position) != len(row[2:]):
            raise SystemExit(f"wrong time or quality: {line}, expected {row}")
        if any(not math.isclose(float(value), target, rel_tol=0, abs_tol=0.000001)
               for value, target in zip(position, row[2:])):
            raise SystemExit(f"wrong coordinates or heading: {line}, expected {row}")
    print("PASS synthetic trajectory, IMU hold, expiry and restored GNSS")


if __name__ == "__main__":
    main()
