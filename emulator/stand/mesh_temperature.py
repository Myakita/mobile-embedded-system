"""In-memory teaching model for three virtual thermometers in a line."""

from collections import deque
from dataclasses import dataclass, field


@dataclass(frozen=True)
class Sample:
    sequence: int
    celsius: float
    ttl: int


@dataclass
class Node:
    neighbors: set[str] = field(default_factory=set)
    seen: set[int] = field(default_factory=set)
    history: list[float] = field(default_factory=list)


class TemperatureMesh:
    links = (("A", "B"), ("B", "C"))

    def __init__(self):
        self.nodes = {name: Node() for name in "ABC"}
        self.events = []

    def discover(self):
        for left, right in self.links:
            for source, target in ((left, right), (right, left)):
                self.nodes[target].neighbors.add(source)
                self.events.append(("HELLO", source, target))

    def publish(self, sample):
        self.nodes["A"].seen.add(sample.sequence)
        queue = deque([("A", "B", sample)])
        while queue:
            source, target, frame = queue.popleft()
            node = self.nodes[target]
            if source not in node.neighbors:
                continue
            self.events.append(("DATA", source, target, frame.sequence, frame.ttl))
            # ACK confirms reception on this hop, including copies from a retry.
            self.events.append(("ACK", target, source, frame.sequence))
            if frame.sequence in node.seen:
                self.events.append(("DUPLICATE", target, frame.sequence))
                continue
            node.seen.add(frame.sequence)

            if target == "C":
                node.history.append(frame.celsius)
                continue
            if frame.ttl <= 1:
                self.events.append(("TTL", target, frame.sequence))
                continue
            for neighbor in sorted(node.neighbors - {source}):
                queue.append((target, neighbor, Sample(frame.sequence, frame.celsius, frame.ttl - 1)))


def main():
    mesh = TemperatureMesh()
    mesh.discover()
    normal = Sample(sequence=1, celsius=21.5, ttl=2)
    mesh.publish(normal)
    mesh.publish(normal)
    mesh.publish(Sample(sequence=2, celsius=22.0, ttl=1))

    assert mesh.nodes["A"].neighbors == {"B"}
    assert mesh.nodes["C"].history == [21.5]
    assert ("ACK", "C", "B", 1) in mesh.events
    assert ("ACK", "B", "A", 1) in mesh.events
    assert ("DUPLICATE", "B", 1) in mesh.events
    assert ("TTL", "B", 2) in mesh.events
    for event in mesh.events:
        print(*event)
    print("C samples:", mesh.nodes["C"].history)


if __name__ == "__main__":
    main()
