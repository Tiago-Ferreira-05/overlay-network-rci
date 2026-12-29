"""Start five nodes on this computer, break a link and show the route being repaired.

Build the node with `make` first, then run `python3 demo.py`. It needs Linux and only the
Python standard library.
"""

import os
import pty
import select
import subprocess
import sys
import termios
import time

HOST = "127.0.0.1"
FIRST_PORT = 15010
NODE_IDS = ["10", "20", "30", "40", "50"]
EDGES = [("10", "20"), ("20", "40"), ("10", "30"), ("30", "50"), ("50", "40")]


class Node:
    """One running copy of ./owr, controlled through a pseudo-terminal."""

    def __init__(self, node_id: str, port: int) -> None:
        self.id = node_id
        self.port = port
        self.terminal, node_side = pty.openpty()
        settings = termios.tcgetattr(node_side)
        settings[3] &= ~termios.ECHO
        termios.tcsetattr(node_side, termios.TCSANOW, settings)
        self.process = subprocess.Popen(["./owr", HOST, str(port)], stdin=node_side,
                                        stdout=node_side, stderr=node_side)
        os.close(node_side)

    def read(self) -> str:
        """Return everything the node has printed since the last read."""
        output = b""
        while select.select([self.terminal], [], [], 0.2)[0]:
            try:
                output += os.read(self.terminal, 4096)
            except OSError:  # the node has exited
                break
        return output.decode().replace("\r", "").strip()

    def run(self, command: str) -> str:
        """Type a command and return what the node prints."""
        self.read()
        os.write(self.terminal, (command + "\n").encode())
        return self.read()

    def stop(self) -> None:
        self.process.kill()
        self.process.wait()
        os.close(self.terminal)


def show(node: Node, command: str) -> None:
    print(f"node {node.id}> {command}\n{node.run(command)}\n")


def run_demo(nodes: dict[str, Node]) -> None:
    for node in nodes.values():
        node.run(f"direct join 001 {node.id}")
    for start, end in EDGES:
        nodes[start].run(f"direct add edge {end} {HOST} {nodes[end].port}")
    nodes["40"].run("announce")

    print("Route from 10 to 40 before the failure\n")
    show(nodes["10"], "show routing 40")

    print("Remove the link between 20 and 40, and watch the messages at node 10\n")
    nodes["10"].run("start monitor")
    nodes["20"].run("remove edge 40")
    print(nodes["10"].read() + "\n")
    nodes["10"].run("end monitor")

    print("Route from 10 to 40 after the repair\n")
    show(nodes["10"], "show routing 40")
    nodes["10"].run("message 40 still here?")
    print(f"node 40 prints: {nodes['40'].read().splitlines()[-1]}")


def main() -> None:
    if not os.path.exists("./owr"):
        sys.exit("Run `make` first to build ./owr")
    nodes: dict[str, Node] = {}
    try:
        for index, node_id in enumerate(NODE_IDS):
            nodes[node_id] = Node(node_id, FIRST_PORT + index)
        time.sleep(0.3)
        for node in nodes.values():
            if node.process.poll() is not None:
                sys.exit(f"Node {node.id} did not start: {node.read()}")
        run_demo(nodes)
    finally:
        for node in nodes.values():
            node.stop()


if __name__ == "__main__":
    main()
