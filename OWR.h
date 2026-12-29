#ifndef OWR_H
#define OWR_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <time.h>
#include <errno.h>
#include <signal.h>

#define MAX_NEIGHBORS 100
#define MAX_NODES 100
#define BUFFER_SIZE 256
#define INF 9999

#define FORWARDING   0  // Node has a known route to destination
#define COORDINATION 1  // Node is searching for a route to destination

#define MAX_PENDING 100

typedef struct {
    int tid;
    time_t send_time;
    int active;
} PendingRequest;

// Routing state variables per destination node as defined in protocol specification
typedef struct {
    int dist[MAX_NODES];             // Distance in hops to each destination
    int succ[MAX_NODES];             // Neighbor index (ni) used to reach each destination
    int state[MAX_NODES];            // FORWARDING or COORDINATION per destination
    int succ_coord[MAX_NODES];       // Neighbor we sent COORD to, per destination
    int coord[MAX_NODES][MAX_NODES]; // COORD messages for dest that neighbor ni has not answered yet
} RoutingState;

// Centralized application node state
typedef struct {
    char ip[16];                  // Node's own IP address (IPv4 dotted decimal)
    char tcp_port[6];             // Port for TCP edge connections (5 digits + null terminator)
    int udp_fd;                   // UDP socket descriptor for server communication
    int tcp_listen_fd;            // TCP listening socket descriptor
    struct sockaddr_in reg_addr;  // Server address for UDP communication
    
    int neighbors[MAX_NEIGHBORS];                 // Active TCP edge descriptors
    char neighbor_ids[MAX_NEIGHBORS][3];          // Corresponding node identifiers
    int num_neighbors;                            // Number of active neighbors
    char tcp_buf[MAX_NEIGHBORS][BUFFER_SIZE * 2]; // Persistent stream buffer
    int tcp_buf_len[MAX_NEIGHBORS];               // Stream buffer length tracked per edge
    
    char net[4];    // Network identifier
    char id[3];     // Node identifier
    int registered; // 1 if registered in a network, 0 otherwise

    int monitor; // 1 if routing messages should be printed to user

    int announced[MAX_NODES]; // 1 if this node has announced itself

    int direct_mode; // 1 if joined via direct_join, 0 if via server

    RoutingState rt;
    PendingRequest pending[MAX_PENDING];
} NodeState;

// Initialization and Setup (events.c)
void setup_udp(NodeState *s, const char *regIP, const char *regUDP);
void setup_tcp(NodeState *s);
void init_routing_state(RoutingState *rt);

// Protocol Commands (commands.c)
void join_network(NodeState *s, int tid, const char *net, const char *id);
void leave_network(NodeState *s, int tid);
void add_edge(NodeState *s, int tid, const char *target_id);
void remove_edge(NodeState *s, const char *target_id);
void show_nodes(NodeState *s, int tid, const char *net);
void show_neighbors(NodeState *s);

void announce(NodeState *s);
void show_routing(NodeState *s, const char *dest_id);
void send_message(NodeState *s, const char *dest_id, const char *msg);

void direct_join(NodeState *s, const char *net, const char *id);
void direct_add_edge(NodeState *s, const char *id, const char *ip, const char *tcp);
void local_cleanup(NodeState *s);

// Event Handlers (events.c)
int handle_stdin(NodeState *s, char *pending_net, char *pending_id);
void handle_udp(NodeState *s, char *pending_net, char *pending_id);
void handle_new_tcp_connection(NodeState *s);
void handle_tcp_data(NodeState *s, int *index);

// Neighbor table (events.c)
int parse_node_id(const char *text);
int add_neighbor(NodeState *s, int fd, const char *id);
void drop_neighbor(NodeState *s, int ni);
void send_known_routes(NodeState *s, int ni);

// Routing Handlers (events.c)
void handle_neighbor_down(NodeState *s, int ni);
void handle_route(NodeState *s, int ni, const char *dest_id, int n);
void handle_coord(NodeState *s, int ni, const char *dest_id);
void handle_uncoord(NodeState *s, int ni, const char *dest_id);
void handle_chat(NodeState *s, const char *origin, const char *dest_id, const char *msg);
void register_req(NodeState *s, int tid);
void handle_timers(NodeState *s);

#endif