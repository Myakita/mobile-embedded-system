"""Evaluate the operator-selected network/branch against an Android hierarchy export."""
import json
import sys
from pathlib import Path


def allows(snapshot, assignment, user):
    network, separator, branch = assignment.partition("/")
    if not separator or snapshot["network"] != network:
        return False
    path = snapshot["userPaths"].get(user)
    return isinstance(path, str) and (path == branch or path.startswith(branch + "/"))


if __name__ == "__main__":
    filename, assignment, user = sys.argv[1:]
    snapshot = json.loads(Path(filename).read_text(encoding="utf-8"))
    print("allow" if allows(snapshot, assignment, user) else "deny")
