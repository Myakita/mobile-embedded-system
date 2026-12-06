"""Teaching model for synthetic temperature samples over two virtual radio hops."""

import argparse
from collections import deque
from contextlib import ExitStack
from dataclasses import dataclass, field
import multiprocessing
import os


@dataclass(frozen=True)
class Sample:
    sequence: int
    celsius: float
    ttl: int


@dataclass
class Node:
    name: str
    neighbors: set[str] = field(default_factory=set)
    seen: set[int] = field(default_factory=set)
    history: list[float] = field(default_factory=list)

    def hello(self, source):
        self.neighbors.add(source)

    def publish(self, sample):
        self.seen.add(sample.sequence)
        return [(self.name, neighbor, sample) for neighbor in sorted(self.neighbors)]

    def receive(self, source, frame):
        if source not in self.neighbors:
            return [], []
        events = [
            ("DATA", source, self.name, frame.sequence, frame.ttl),
            # ACK confirms reception on this hop, including copies from a retry.
            ("ACK", self.name, source, frame.sequence),
        ]
        if frame.sequence in self.seen:
            events.append(("DUPLICATE", self.name, frame.sequence))
            return events, []
        self.seen.add(frame.sequence)

        if self.name == "C":
            self.history.append(frame.celsius)
            return events, []
        if frame.ttl <= 1:
            events.append(("TTL", self.name, frame.sequence))
            return events, []
        forwarded = Sample(frame.sequence, frame.celsius, frame.ttl - 1)
        return events, [
            (self.name, neighbor, forwarded) for neighbor in sorted(self.neighbors - {source})
        ]

    def snapshot(self):
        return os.getpid(), self.history


def run_node(name, channel):
    with channel:
        node = Node(name)
        while True:
            try:
                operation, args = channel.recv()
            except EOFError:
                return
            channel.send(getattr(node, operation)(*args))


def start_node(stack, name, context):
    parent, worker = context.Pipe()
    stack.enter_context(parent)
    with worker:
        process = context.Process(name=f"thermometer-{name}", target=run_node, args=(name, worker))
        process.start()

    def close():
        parent.close()
        process.join(timeout=3)
        if process.is_alive():
            process.terminate()
            process.join()
        process.close()

    stack.callback(close)

    def exchange(operation, *args):
        parent.send((operation, args))
        if not parent.poll(3):
            raise RuntimeError(f"virtual node {name} did not answer {operation}")
        return parent.recv()

    return exchange


def local_node(name):
    node = Node(name)

    def exchange(operation, *args):
        return getattr(node, operation)(*args)

    return exchange


class TemperatureMesh:
    links = (("A", "B"), ("B", "C"))

    def __init__(self, nodes):
        self.nodes = nodes
        self.events = []

    def discover(self):
        for left, right in self.links:
            for source, target in ((left, right), (right, left)):
                self.nodes[target]("hello", source)
                self.events.append(("HELLO", source, target))

    def publish(self, sample):
        queue = deque(self.nodes["A"]("publish", sample))
        while queue:
            source, target, frame = queue.popleft()
            events, forwards = self.nodes[target]("receive", source, frame)
            self.events.extend(events)
            queue.extend(forwards)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--processes", action="store_true", help="run A, B and C in separate processes")
    args = parser.parse_args()

    with ExitStack() as stack:
        if args.processes:
            context = multiprocessing.get_context("spawn")
            nodes = {name: start_node(stack, name, context) for name in "ABC"}
        else:
            nodes = {name: local_node(name) for name in "ABC"}
        mesh = TemperatureMesh(nodes)
        mesh.discover()
        normal = Sample(sequence=1, celsius=21.5, ttl=2)
        mesh.publish(normal)
        mesh.publish(normal)
        mesh.publish(Sample(sequence=2, celsius=22.0, ttl=1))
        snapshots = {name: node("snapshot") for name, node in nodes.items()}

    expected_events = [
        ("HELLO", "A", "B"),
        ("HELLO", "B", "A"),
        ("HELLO", "B", "C"),
        ("HELLO", "C", "B"),
        ("DATA", "A", "B", 1, 2),
        ("ACK", "B", "A", 1),
        ("DATA", "B", "C", 1, 1),
        ("ACK", "C", "B", 1),
        ("DATA", "A", "B", 1, 2),
        ("ACK", "B", "A", 1),
        ("DUPLICATE", "B", 1),
        ("DATA", "A", "B", 2, 1),
        ("ACK", "B", "A", 2),
        ("TTL", "B", 2),
    ]
    if mesh.events != expected_events or snapshots["C"][1] != [21.5]:
        raise RuntimeError(f"unexpected mesh result: {mesh.events}, {snapshots}")
    if args.processes:
        pids = {name: snapshot[0] for name, snapshot in snapshots.items()}
        if len(set(pids.values())) != 3 or os.getpid() in pids.values():
            raise RuntimeError(f"expected three separate node processes: {pids}")
        print("Node PIDs:", pids)
    for event in mesh.events:
        print(*event)
    print("C samples:", snapshots["C"][1])


if __name__ == "__main__":
    main()
