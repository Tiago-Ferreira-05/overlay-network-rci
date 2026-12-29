#include "OWR.h"

void join_network(NodeState *s, int tid, const char *net, const char *id){
    if (parse_node_id(id) == -1) {
        printf("Error: Node IDs go from 00 to 99.\n");
        return;
    }
    if (s->registered) {
        printf("Error: Already registered in the network %s as node %s.\n", s->net, s->id);
        return;
    }
    char out_buf[BUFFER_SIZE];
    sprintf(out_buf, "REG %03d 0 %s %s %s %s\n", tid, net, id, s->ip, s->tcp_port);
    sendto(s->udp_fd, out_buf, strlen(out_buf), 0, (struct sockaddr*)&s->reg_addr, sizeof(s->reg_addr));
    register_req(s, tid);
}

void leave_network(NodeState *s, int tid) {
    if (!s->registered) {
        printf("Error: Not registered.\n");
        return;
    }
    if (s->direct_mode) {
        local_cleanup(s);
        printf("Left network %s (direct).\n", s->net);
    } else {
        char out_buf[BUFFER_SIZE];
        sprintf(out_buf, "REG %03d 3 %s %s\n", tid, s->net, s->id);
        sendto(s->udp_fd, out_buf, strlen(out_buf), 0, (struct sockaddr*)&s->reg_addr, sizeof(s->reg_addr));
        register_req(s, tid);
    }
}

void add_edge(NodeState *s, int tid, const char *target_id) {
    if (!s->registered) {
        printf("Error: Join a network first.\n");
        return;
    }
    if (strcmp(target_id, s->id) == 0) {
        printf("Error: Cannot connect to yourself.\n");
        return;
    }
    for (int i = 0; i < s->num_neighbors; i++) {
        if (strcmp(s->neighbor_ids[i], target_id) == 0) {
            printf("Error: Edge already exists.\n");
            return;
        }
    }
    char out_buf[BUFFER_SIZE];
    sprintf(out_buf, "CONTACT %03d 0 %s %s\n", tid, s->net, target_id);
    sendto(s->udp_fd, out_buf, strlen(out_buf), 0, (struct sockaddr*)&s->reg_addr, sizeof(s->reg_addr));
    register_req(s, tid);
}

void remove_edge(NodeState *s, const char *target_id) {
    if (!s->registered) {
        printf("Error: Join a network first.\n");
        return;
    }
    if (strcmp(target_id, s->id) == 0) {
        printf("Error: Cannot disconnect from yourself.\n");
        return;
    }

    int found = 0;
    for (int ni = 0; ni < s->num_neighbors; ni++) {
        if (strcmp(s->neighbor_ids[ni], target_id) == 0) {
            drop_neighbor(s, ni);
            found = 1; 
            printf("Edge with %s removed.\n", target_id);
            break;
        }
    }
    if (!found) printf("Error: No edge with node %s.\n", target_id);
}

void show_nodes(NodeState *s, int tid, const char *net) {
    char out_buf[BUFFER_SIZE];
    sprintf(out_buf, "NODES %03d 0 %s\n", tid, net);
    sendto(s->udp_fd, out_buf, strlen(out_buf), 0, (struct sockaddr*)&s->reg_addr, sizeof(s->reg_addr));
    register_req(s, tid);
}

void show_neighbors(NodeState *s) {
    if (s->num_neighbors == 0) printf("No active neighbors.\n");
    for (int i = 0; i < s->num_neighbors; i++) {
        if (s->neighbor_ids[i][0] != '\0') printf("Neighbor: %s\n", s->neighbor_ids[i]);
    }
}

void announce(NodeState *s) {
    if (!s->registered) {
        printf("Error: Join a network first.\n");
        return;
    }

    if (s->num_neighbors == 0) {
        printf("Error: No neighbors to announce to.\n");
        return;
    }

    if (s->announced[atoi(s->id)]) {
        printf("Error: Already announced.\n");
        return;
    }

    int myid = atoi(s->id);
    char out_buf[BUFFER_SIZE];

    // Register self as reachable in 0 hops
    s->rt.dist[myid]  = 0;
    s->rt.succ[myid]  = -1; // No next hop needed to reach self
    s->rt.state[myid] = FORWARDING;

    // Broadcast to all neighbors
    sprintf(out_buf, "ROUTE %s 0\n", s->id);
    for (int i = 0; i < s->num_neighbors; i++) {
        if (s->monitor)
            printf("[ROUTE %s 0 sent to %s]\n", s->id, s->neighbor_ids[i]);
        if (write(s->neighbors[i], out_buf, strlen(out_buf)) == -1)
            perror("Error: Route announcement write");
    }

    s->announced[myid] = 1;
    printf("Announced as %s.\n", s->id);
}

void show_routing(NodeState *s, const char *dest_id) {
    int dest = parse_node_id(dest_id);
    if (dest == -1) {
        printf("Error: Node IDs go from 00 to 99.\n");
        return;
    }

    if (s->announced[dest] == 0) {
        printf("Error: There is no destination %s announced.\n", dest_id);
        return;
    } else {
        if (s->rt.state[dest] == FORWARDING) {
            const char *succ_str = (s->rt.succ[dest] == -1)? "-1" : s->neighbor_ids[s->rt.succ[dest]];
            if (s->rt.succ[dest] == -1 && s->rt.dist[dest] == 0){
                printf("State = FORWARDING --- Successor = Self --- Distance = 0 hops\n");
            } else {
                    printf("State = FORWARDING --- Successor = %s --- Distance = %d hops\n", succ_str, s->rt.dist[dest]);
                }
        } else if (s->rt.state[dest] == COORDINATION) {
            const char *succ_str = (s->rt.succ[dest] == -1)? "-1" : s->neighbor_ids[s->rt.succ[dest]];
            const char *succ_coord_str = (s->rt.succ_coord[dest] == -1)? "-1" : s->neighbor_ids[s->rt.succ_coord[dest]];
            printf("State = COORDINATION --- Successor = %s --- Distance = %d --- Successor Coord = %s\n", succ_str, s->rt.dist[dest], succ_coord_str);
        }
    }
}

void send_message(NodeState *s, const char *dest_id, const char *msg) {
    if (!s->registered) {
        printf("Error: Join a network first.\n");
        return;
    }

    int dest = parse_node_id(dest_id);
    if (dest == -1) {
        printf("Error: Node IDs go from 00 to 99.\n");
        return;
    }

    if (s->announced[dest] == 0) {
        printf("Error: There is no destination %s announced.\n", dest_id);
        return;
    }

    if (s->rt.dist[dest] == INF || s->rt.succ[dest] == -1) {
        printf("Error: No route to %s.\n", dest_id);
        return;
    }

    char out_buf[BUFFER_SIZE];

    sprintf(out_buf, "CHAT %s %s %s\n", s->id, dest_id, msg);
    if (write(s->neighbors[s->rt.succ[dest]], out_buf, strlen(out_buf)) == -1)
        perror("Error: Message send write");
}

void local_cleanup(NodeState *s) {
    for (int i = 0; i < s->num_neighbors; i++) {
        close(s->neighbors[i]);
    }
    s->num_neighbors = 0;
    s->registered = 0;
    s->direct_mode = 0;
    
    // Purge stale routing data for future joins
    init_routing_state(&s->rt);
    memset(s->announced, 0, sizeof(s->announced));
}

void direct_join(NodeState *s, const char *net, const char *id) {
    if (parse_node_id(id) == -1) {
        printf("Error: Node IDs go from 00 to 99.\n");
        return;
    }
    if (s->registered) {
        printf("Error: Already registered in network %s as node %s.\n", s->net, s->id);
        return;
    }

    strncpy(s->net, net, 3);
    s->net[3] = '\0';
    strncpy(s->id, id, 2);
    s->id[2] = '\0';
    s->registered = 1;
    s->rt.dist[atoi(s->id)] = 0;
    s->direct_mode = 1; // Required for local_cleanup

    printf("Joined network %s as %s (direct, no server).\n", s->net, s->id);
}

void direct_add_edge(NodeState *s, const char *id, const char *ip, const char *tcp) {
    // Validation checks 
    if (!s->registered) {
        printf("Error: Join a network first.\n");
        return;
    }
    if (strcmp(id, s->id) == 0) {
        printf("Error: Cannot connect to yourself.\n");
        return;
    }

    for (int i = 0; i < s->num_neighbors; i++) {
        if (strcmp(s->neighbor_ids[i], id) == 0) {
            printf("Error: Edge already exists.\n");
            return;
        }
    }

    // Resolve peer address
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(ip, tcp, &hints, &res) != 0) {
        fprintf(stderr, "Error: Could not resolve peer address %s:%s\n", ip, tcp);
        return;
    }

    // Create socket and attempt connection
    int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock == -1) {
        perror("Socket error");
        freeaddrinfo(res);
        return;
    }

    if (connect(sock, res->ai_addr, res->ai_addrlen) == 0) {
        int ni = add_neighbor(s, sock, id);
        if (ni == -1) {
            printf("Error: Too many neighbors.\n");
            close(sock);
            freeaddrinfo(res);
            return;
        }

        char out_buf[BUFFER_SIZE];
        sprintf(out_buf, "NEIGHBOR %s\n", s->id);
        if (write(sock, out_buf, strlen(out_buf)) == -1) perror("Neighbor ID write error");
        send_known_routes(s, ni);
        printf("Direct edge established with node %s.\n", id);
    } else {
        printf("Error: Connection to peer %s at %s:%s failed.\n", id, ip, tcp);
        close(sock);
    }

    freeaddrinfo(res);
}