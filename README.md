# Overlay network with route repair

A network node written in C for Linux. Nodes connect to each other over TCP, agree on the
shortest route to every destination, and find a new route by themselves when a link fails. Chat
messages travel over these routes from node to node.

![The route from node 10 to node 40, before and after the link between 20 and 40 is removed](docs/route_repair.svg)

In this run with five nodes, node 10 reaches node 40 through node 20. When the link between 20
and 40 is removed, node 10 switches to the longer route through 30 and 50, and its next message
still arrives.

Course project by Tiago Ferreira and Vicente Rosa (Computer Networks and the Internet, Instituto
Superior Técnico, 2025/26). The course staff designed the protocol, and we wrote the
implementation.

## Try it

You need Linux, `gcc`, `make` and Python 3.9 or later. The demo starts the five nodes on your
computer, removes the link and prints what node 10 sees:

```bash
make
python3 demo.py
```

These are the messages at node 10 during the repair:

```
[COORD 40 from 20]          20 lost its route to 40
[COORD 40 sent to 20]       10 was using 20, so it stops and asks its neighbors
[COORD 40 sent to 30]
[UNCOORD 40 from 20]        20 does not depend on 10
[ROUTE 40 2 from 30]        30 can reach 40 in 2 hops
[UNCOORD 40 from 30]        30 does not depend on 10
[ROUTE 40 3 sent to 20]     10 now has a route of 3 hops and shares it
[ROUTE 40 3 sent to 30]
[UNCOORD 40 sent to 20]     20 can use 10 again
[ROUTE 40 4 from 20]        20 now reaches 40 in 4 hops, through 10
```

## How it works

For each destination, a node stores its distance in hops and the neighbor to send messages to.
When a node announces itself, `ROUTE` messages spread through the network, and each node keeps the
shortest distance it hears.

The difficult case is a failed link. If node 20 simply asked its neighbors for another route,
node 10 could offer the one that goes through node 20 itself, and messages would circle between
them. To avoid that, a node that loses its route sends `COORD` to its neighbors. Any neighbor that
was routing through it gives up that route first and repeats the question to its own neighbors.
Each one answers `UNCOORD` once it no longer depends on the node that asked, and only then does
that node choose a new route.

Each node is a single thread. One `select()` loop waits for the keyboard, the registration server
(UDP), new connections and messages from neighbors (TCP). TCP can split a message or join several
together, so each connection has its own buffer, and the node only handles complete lines.

| File | Contents |
|---|---|
| `OWR.c` | Startup and the main loop |
| `events.c` | Connections, message handling and routing |
| `commands.c` | Commands typed by the user |
| `OWR.h` | Data structures and constants |
| `demo.py` | The demo above |

## Run your own network

Start each node in its own terminal, with its IP address and TCP port:

```bash
./owr 127.0.0.1 15010
```

Then connect them with these commands:

| Command | Effect |
|---|---|
| `direct join 001 10` | Join network 001 as node 10 |
| `direct add edge 20 127.0.0.1 15011` | Connect to node 20 at that address |
| `announce` | Tell the network that this node can be reached |
| `show routing 40` | Show the route to node 40 |
| `message 40 hello` | Send a message to node 40 |
| `remove edge 20` | Close the link to node 20 |
| `start monitor` | Print every routing message |

`help` lists all the commands and their short forms. The commands `join`, `add edge` and
`show nodes` find other nodes through the course's registration server. By default they use the
address given in the course, which may not be reachable from elsewhere. To use another server that
speaks the same protocol, add its IP address and UDP port after the TCP port.

## Limitations

- IDs have two digits, so a network has at most 100 nodes.
- Every link counts as one hop, whatever its speed.
- Messages are not encrypted, and nodes do not check who is connecting.
