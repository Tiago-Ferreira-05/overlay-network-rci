#include "OWR.h"

static void forget_candidate(NodeState *s, int dest, int ni);

void setup_udp(NodeState *s, const char *regIP, const char *regUDP) {
    struct addrinfo hints, *res; // hints for getaddrinfo and result pointer
    int errcode;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;      // Use IPv4
    hints.ai_socktype = SOCK_DGRAM; // UDP for node-server communication

    // Resolve the Node Server's address (human to binary).
    errcode = getaddrinfo(regIP, regUDP, &hints, &res);
    if (errcode != 0) {
        fprintf(stderr, "UDP getaddrinfo error: %s\n", gai_strerror(errcode));
        exit(1);
    }

    // Create the UDP socket.
    s->udp_fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s->udp_fd == -1) {
        perror("UDP socket error");
        freeaddrinfo(res);
        exit(1);
    }
    
    // Store the server address for future sendto() calls.
    s->reg_addr = *(struct sockaddr_in*)res->ai_addr;
    freeaddrinfo(res);
}

void setup_tcp(NodeState *s) {
    struct addrinfo hints, *res; // hints for getaddrinfo and result pointer
    int errcode;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;       // Use IPv4
    hints.ai_socktype = SOCK_STREAM; // TCP for stream-based edges
    hints.ai_flags = AI_PASSIVE;     // Allow binding to local interfaces

    // Resolve local address and port for the node's server side.
    errcode = getaddrinfo(s->ip, s->tcp_port, &hints, &res);
    if (errcode != 0) {
        fprintf(stderr, "TCP getaddrinfo error: %s\n", gai_strerror(errcode));
        exit(1);
    }

    // Create the TCP socket.
    s->tcp_listen_fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s->tcp_listen_fd == -1) {
        perror("TCP socket error");
        freeaddrinfo(res);
        exit(1);
    }

    // Let a restarted node reuse its port at once instead of waiting about a minute
    int reuse = 1;
    setsockopt(s->tcp_listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    // Bind the socket to the specified local TCP port.
    if (bind(s->tcp_listen_fd, res->ai_addr, res->ai_addrlen) == -1) {
        perror("TCP bind error");
        freeaddrinfo(res);
        exit(1);
    }

    // Start listening for incoming TCP connection requests.
    if (listen(s->tcp_listen_fd, 5) == -1) {
        perror("TCP listen error");
        freeaddrinfo(res);
        exit(1);
    }
    
    freeaddrinfo(res);
}

void init_routing_state(RoutingState *rt) {
    for (int i = 0; i < MAX_NODES; i++) {
        rt->dist[i] = INF;         // Initially, all destinations are unreachable
        rt->succ[i] = -1;          // No next hop known
        rt->state[i] = FORWARDING; // Start in forwarding state
        rt->succ_coord[i] = -1;    // No neighbor sent COORD yet
        // coord[dest][ni] initialized to 0 by memset in NodeState initialization
    }
}

// Return the ID as a number from 0 to 99, or -1 if the text is not one or two digits.
int parse_node_id(const char *text) {
    size_t len = strlen(text);
    if (len < 1 || len > 2 || strspn(text, "0123456789") != len) return -1;
    return atoi(text);
}

// Store a new edge and return its index, or -1 if the table is full.
int add_neighbor(NodeState *s, int fd, const char *id) {
    if (s->num_neighbors >= MAX_NEIGHBORS) return -1;

    int ni = s->num_neighbors++;
    s->neighbors[ni] = fd;
    snprintf(s->neighbor_ids[ni], sizeof(s->neighbor_ids[ni]), "%s", id);
    s->tcp_buf[ni][0] = '\0';
    s->tcp_buf_len[ni] = 0;
    for (int dest = 0; dest < MAX_NODES; dest++) s->rt.coord[dest][ni] = 0;
    return ni;
}

// Repair the routes that used this edge, close it and move the last neighbor into its place.
void drop_neighbor(NodeState *s, int ni) {
    handle_neighbor_down(s, ni);
    close(s->neighbors[ni]);

    int last = --s->num_neighbors;
    if (ni == last) return;

    s->neighbors[ni] = s->neighbors[last];
    strcpy(s->neighbor_ids[ni], s->neighbor_ids[last]);
    memcpy(s->tcp_buf[ni], s->tcp_buf[last], sizeof(s->tcp_buf[ni]));
    s->tcp_buf_len[ni] = s->tcp_buf_len[last];

    for (int dest = 0; dest < MAX_NODES; dest++) {
        if (s->rt.succ[dest] == last) s->rt.succ[dest] = ni;
        if (s->rt.succ_coord[dest] == last) s->rt.succ_coord[dest] = ni;
        s->rt.coord[dest][ni] = s->rt.coord[dest][last];
        s->rt.coord[dest][last] = 0;
    }
}

// Tell a new neighbor every announced destination we can currently reach.
void send_known_routes(NodeState *s, int ni) {
    char out_buf[BUFFER_SIZE];
    for (int dest = 0; dest < MAX_NODES; dest++) {
        if (s->rt.state[dest] != FORWARDING || s->rt.dist[dest] == INF || !s->announced[dest]) continue;
        sprintf(out_buf, "ROUTE %02d %d\n", dest, s->rt.dist[dest]);
        if (s->monitor) printf("[ROUTE %02d %d sent to %s]\n", dest, s->rt.dist[dest], s->neighbor_ids[ni]);
        if (write(s->neighbors[ni], out_buf, strlen(out_buf)) == -1) perror("Error: Route announcement write");
    }
}

int handle_stdin(NodeState *s, char *pending_net, char *pending_id) {
    char buffer[BUFFER_SIZE + 1];

    if (fgets(buffer, BUFFER_SIZE, stdin) == NULL) return 0; // EOF or error
    int tid = rand() % 1000; // Generate random transaction ID

    /* strtok_r(str, delim, &saveptr): each call returns the next chunk of str up to the next delim.
     * Pass the original string on the first call, then NULL to continue from where saveptr left off.
     * The _r variant stores position in saveptr instead of a hidden global variable. */

    // Create a copy for tokenization since strtok modifies the string
    char buffer_copy[BUFFER_SIZE + 1];
    strcpy(buffer_copy, buffer);

    // Tokenize input to get argument count and individual strings
    char *args[20];
    int argc = 0;
    char *token = strtok(buffer_copy, " \t\n");

    while (token != NULL && argc < 20) {
        args[argc++] = token;
        token = strtok(NULL, " \t\n");
    }

    if (argc == 0) return 1; // Ignore empty lines

    // Command parsing shorthands
    char *cmd  = args[0];
    char *arg1 = (argc > 1) ? args[1] : "";
    char *arg2 = (argc > 2) ? args[2] : "";

    // Process UI commands.
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "h") == 0) {
        printf("Available commands:\n");
        printf(" join (j) <net> <id>                    - Join a network with specified ID\n");
        printf(" leave (l)                              - Leave the current network\n");
        printf(" show nodes (n) <net>                   - Show nodes in a network\n");
        printf(" show neighbors (sg)                    - Show direct neighbors\n");
        printf(" show routing (sr) <dest>               - Show routing info for a destination\n");
        printf(" add edge (ae) <id>                     - Add a direct edge to a neighbor\n");
        printf(" remove edge (re) <id>                  - Remove an existing edge to a neighbor\n");
        printf(" announce (a)                           - Announce self to neighbors\n");
        printf(" start monitor (sm)                     - Start printing routing messages\n");
        printf(" end monitor (em)                       - Stop printing routing messages\n");
        printf(" message (m) <dest> <msg>               - Send a message to a destination\n");
        printf(" direct join (dj) <net> <id>            - Join a network directly without server\n");
        printf(" direct add edge (dae) <id> <ip> <tcp>  - Add edge directly without server\n");
        printf(" exit (x)                               - Exit the application\n");
    } else if (strcmp(cmd, "exit") == 0 || strcmp(cmd, "x") == 0) {
        // Graceful shutdown: unregister if needed.
        if (s->registered) leave_network(s, tid);
        return 0;
    } else if (strcmp(cmd, "join") == 0 || strcmp(cmd, "j") == 0) {
        // Transmit UDP REG to server.
        if (argc >= 3) {
            strncpy(pending_net, arg1, 3); pending_net[3] = '\0';
            strncpy(pending_id,  arg2, 2); pending_id[2]  = '\0';
            join_network(s, tid, pending_net, pending_id);
        } else printf("Error: Invalid join command. Usage:\n join <net> <id>\n");
    } else if (strcmp(cmd, "leave") == 0 || strcmp(cmd, "l") == 0) {
        leave_network(s, tid);
    } else if (strcmp(cmd, "show") == 0 || strcmp(cmd, "n") == 0 || strcmp(cmd, "sg") == 0 || strcmp(cmd, "sr") == 0) {
        if (strcmp(arg1, "nodes") == 0 || strcmp(cmd, "n") == 0) {
            char net[4];
            if (strcmp(cmd, "n") == 0) strncpy(net, arg1, 3); // command "n net"
            else strncpy(net, arg2, 3);                       // command "show nodes net"
            net[3] = '\0';
            if (net[0] == '\0') printf("Error: Invalid show nodes command. Usage:\n show nodes (n) <net>\n");
            else show_nodes(s, tid, net);
        } else if (strcmp(arg1, "neighbors") == 0 || strcmp(cmd, "sg") == 0) {
            show_neighbors(s);
        } else if (strcmp(arg1, "routing") == 0 || strcmp(cmd, "sr") == 0) {
            char dest[3];
            if (strcmp(cmd, "sr") == 0) strncpy(dest, arg1, 2); // command "sr dest"
            else strncpy(dest, arg2, 2);                        // command "show routing dest"
            dest[2] = '\0';
            if (dest[0] == '\0') printf("Error: Invalid show routing command. Usage:\n show routing (sr) <dest>\n");
            else show_routing(s, dest);
        } else {
            printf("Error: Invalid show command. Usage:\n show nodes (sn) <net>\n show neighbors (sg)\n show routing (sr) <dest>\n");
        }
    } else if (strcmp(cmd, "add") == 0 || strcmp(cmd, "ae") == 0) {
        if (strcmp(arg1, "edge") == 0 || strcmp(cmd, "ae") == 0) {
            char target_id[3];
            if (strcmp(cmd, "ae") == 0) strncpy(target_id, arg1, 2); // command "ae id"
            else strncpy(target_id, arg2, 2);                        // command "add edge id"
            target_id[2] = '\0';
            if (target_id[0] == '\0') printf("Error: Invalid add edge command. Usage:\n add edge (ae) <id>\n");
            else add_edge(s, tid, target_id);
        } else {
            printf("Error: Invalid add command. Usage:\n add edge (ae) <id>\n");
        }
    } else if (strcmp(cmd, "remove") == 0 || strcmp(cmd, "re") == 0) {
        if (strcmp(arg1, "edge") == 0 || strcmp(cmd, "re") == 0) {
            char target_id[3];
            if (strcmp(cmd, "re") == 0) strncpy(target_id, arg1, 2); // command "re id"
            else strncpy(target_id, arg2, 2);                        // command "remove edge id"
            target_id[2] = '\0';
            if (target_id[0] == '\0') printf("Error: Invalid remove edge command. Usage:\n remove edge (re) <id>\n");
            else remove_edge(s, target_id);
        } else {
            printf("Error: Invalid remove command. Usage:\n remove edge (re) <id>\n");
        }
    } else if (strcmp(cmd, "announce") == 0 || strcmp(cmd, "a") == 0) {
        announce(s);
    } else if (strcmp(cmd, "start") == 0 || strcmp(cmd, "sm") == 0) {
        if (strcmp(arg1, "monitor") == 0 || strcmp(cmd, "sm") == 0) {
            s->monitor = 1;
            printf("Monitor started.\n");
        } else {
            printf("Error: Invalid start command. Usage:\n start monitor (sm)\n");
        }
    } else if (strcmp(cmd, "end") == 0 || strcmp(cmd, "em") == 0) {
        if (strcmp(arg1, "monitor") == 0 || strcmp(cmd, "em") == 0) {
            s->monitor = 0;
            printf("Monitor ended.\n");
        } else {
            printf("Error: Invalid end command. Usage:\n end monitor (em)\n");
        }
    } else if (strcmp(cmd, "message") == 0 || strcmp(cmd, "m") == 0) {
        if (argc < 3) {
            printf("Error: Invalid message command. Usage:\n message (m) <dest> <msg>\n");
        } else {
            // Reconstruct the message body from all remaining tokens after dest
            char msg[129] = "";
            for (int i = 2; i < argc; i++) {
                if (i > 2) strncat(msg, " ", sizeof(msg) - strlen(msg) - 1);
                strncat(msg, args[i], sizeof(msg) - strlen(msg) - 1);
            }
            send_message(s, arg1, msg);
        }
    } else if (strcmp(cmd, "direct") == 0 || strcmp(cmd, "dj") == 0 || strcmp(cmd, "dae") == 0) {
        if (strcmp(arg1, "join") == 0 || strcmp(cmd, "dj") == 0) {
            char net[4], id[3];
            if (strcmp(cmd, "dj") == 0) {
                // command "dj net id"
                if (argc >= 3) {
                    strncpy(net, arg1, 3); net[3] = '\0';
                    strncpy(id,  arg2, 2); id[2]  = '\0';
                    direct_join(s, net, id);
                } else printf("Error: Invalid direct join command. Usage:\n direct join (dj) <net> <id>\n");
            } else {
                // command "direct join net id"
                char *dj_net = (argc > 2) ? args[2] : "";
                char *dj_id  = (argc > 3) ? args[3] : "";
                if (dj_net[0] == '\0' || dj_id[0] == '\0') {
                    printf("Error: Invalid direct join command. Usage:\n direct join (dj) <net> <id>\n");
                } else {
                    strncpy(net, dj_net, 3); net[3] = '\0';
                    strncpy(id,  dj_id,  2); id[2]  = '\0';
                    direct_join(s, net, id);
                }
            }
        } else if ((strcmp(arg1, "add") == 0 && strcmp(arg2, "edge") == 0) || strcmp(cmd, "dae") == 0) {
            char id[3], ip[16], tcp[6];
            if (strcmp(cmd, "dae") == 0) {
                // command "dae id ip tcp"
                if (argc >= 4) {
                    strncpy(id,  args[1], 2); id[2]  = '\0';
                    strncpy(ip,  args[2], 15); ip[15] = '\0';
                    strncpy(tcp, args[3], 5);  tcp[5] = '\0';
                    direct_add_edge(s, id, ip, tcp);
                } else printf("Error: Invalid direct add edge command. Usage:\n direct add edge (dae) <id> <ip> <tcp>\n");
            } else {
                // command "direct add edge id ip tcp"
                if (argc >= 6) {
                    strncpy(id,  args[3], 2); id[2]  = '\0';
                    strncpy(ip,  args[4], 15); ip[15] = '\0';
                    strncpy(tcp, args[5], 5);  tcp[5] = '\0';
                    direct_add_edge(s, id, ip, tcp);
                } else printf("Error: Invalid direct add edge command. Usage:\n direct add edge (dae) <id> <ip> <tcp>\n");
            }
        } else {
            printf("Error: Invalid direct command. Usage:\n direct join (dj) <net> <id>\n direct add edge (dae) <id> <ip> <tcp>\n");
        }
    } else {
        printf("Error: Unknown command. Type 'help' or 'h' for a list of available commands.\n");
    }
    return 1;
}

void handle_udp(NodeState *s, char *pending_net, char *pending_id) {
    char buffer[BUFFER_SIZE + 1], out_buf[BUFFER_SIZE + 1];
    int n_bytes = recvfrom(s->udp_fd, buffer, BUFFER_SIZE, 0, NULL, NULL);
    if (n_bytes > 0) {
        buffer[n_bytes] = '\0';
        char type[16]; int tid_in, op;
        if (sscanf(buffer, "%15s %d %d", type, &tid_in, &op) >= 3) {
            for (int i = 0; i < MAX_PENDING; i++) {
                if (s->pending[i].active && s->pending[i].tid == tid_in) {
                    s->pending[i].active = 0;
                    break;
                }
            }
            if (strcmp(type, "REG") == 0) {
                if (op == 1) {
                    strncpy(s->net, pending_net, 4);
                    strncpy(s->id, pending_id, 3);
                    s->registered = 1;
                    s->rt.dist[atoi(s->id)] = 0; // Distance to self is always 0
                    printf("Successfully joined network %s as %s.\n", s->net, s->id);
                } else if (op == 2) {
                    printf("Error: Network is full.\n");
                } else if (op == 4) {
                    s->registered = 0;
                    for (int i = 0; i < s->num_neighbors; i++) close(s->neighbors[i]);
                    s->num_neighbors = 0;
                    init_routing_state(&s->rt);
                    memset(s->announced, 0, sizeof(s->announced));
                    printf("Left network %s.\n", s->net);
                } else {
                    printf("Error: Registration failed with code %d.\n", op);
                }
            } else if (strcmp(type, "CONTACT") == 0) {
                if (op == 1) {
                    // TCP CLIENT SETUP: Connect to a Peer resolved by Server
                    char id[3], target_ip[16], target_tcp[6];
                    struct addrinfo client_hints, *client_res;
                    int client_sock;

                    // Parse the contact information from the server's response.
                    if (sscanf(buffer, "%*s %*d %*d %*s %2s %15s %5s", id, target_ip, target_tcp) != 3) {
                        fprintf(stderr, "Error: malformed CONTACT response.\n");
                        return;
                    }


                    memset(&client_hints, 0, sizeof(client_hints));
                    client_hints.ai_family = AF_INET;       // Use IPv4
                    client_hints.ai_socktype = SOCK_STREAM; // TCP for stream-based edges

                    // Resolve the peer node's address.
                    int errcode = getaddrinfo(target_ip, target_tcp, &client_hints, &client_res);
                    if (errcode != 0) {
                        fprintf(stderr, "Peer getaddrinfo error: %s\n", gai_strerror(errcode));
                        return;
                    }

                    // Create the TCP socket for the outbound edge.
                    client_sock = socket(client_res->ai_family, client_res->ai_socktype, client_res->ai_protocol);
                    if (client_sock == -1) {
                        perror("Peer TCP socket error");
                        freeaddrinfo(client_res);
                        return;
                    }

                    // Establish the TCP connection to the peer
                    if (connect(client_sock, client_res->ai_addr, client_res->ai_addrlen) == 0) {
                        // Successfully connected: update local neighbor state.
                        int ni = add_neighbor(s, client_sock, id);
                        if (ni == -1) {
                            printf("Error: Too many neighbors.\n");
                            close(client_sock);
                            freeaddrinfo(client_res);
                            return;
                        }

                        // Transmit protocol-specific ID announcement to the new neighbor
                        sprintf(out_buf, "NEIGHBOR %s\n", s->id);
                        if (write(client_sock, out_buf, strlen(out_buf)) == -1) {
                            perror("Neighbor ID write error");
                        }

                        send_known_routes(s, ni);
                        printf("Edge established with %s.\n", id);
                    } else { 
                        printf("Error: Connection to peer %s failed.\n", id); 
                        close(client_sock); 
                    }

                    // Cleanup temporary address info
                    freeaddrinfo(client_res);
                } else if (op == 2) {
                    printf("Error: Node not found in server database.\n");
                } else {
                    printf("Error: CONTACT request failed with code %d.\n", op);
                }
            } else if (strcmp(type, "NODES") == 0) {
                if (op == 1) {
                    printf("Registered nodes:\n%s", buffer);
                } else {
                    printf("Error: Failed to retrieve nodes list.\n");
                }
            }
        }
    }
}

void handle_new_tcp_connection(NodeState *s) {
    struct sockaddr_in client_addr;
    socklen_t client_len = sizeof(client_addr);

    // Accept a new client connection
    int new_fd = accept(s->tcp_listen_fd, (struct sockaddr *)&client_addr, &client_len);
    if (new_fd == -1) {
        perror("Error accepting new TCP connection");
        return;
    }
    if (add_neighbor(s, new_fd, "") == -1) close(new_fd); // ID arrives in the NEIGHBOR message
}

void handle_tcp_data(NodeState *s, int *index) {
    int ni = *index;
    
    /* Append new data to the persistent buffer, leaving room for the final '\0' */
    int space = (int)sizeof(s->tcp_buf[ni]) - 1 - s->tcp_buf_len[ni];
    int n_read = read(s->neighbors[ni], s->tcp_buf[ni] + s->tcp_buf_len[ni], space);

    if (n_read <= 0) {
        printf("Edge with %s disconnected.\n", s->neighbor_ids[ni]);
        drop_neighbor(s, ni);
        (*index)--;
        return;
    }

    s->tcp_buf_len[ni] += n_read;
    s->tcp_buf[ni][s->tcp_buf_len[ni]] = '\0';

    char *newline;
    // Process all complete, newline-terminated messages in the buffer
    while ((newline = strchr(s->tcp_buf[ni], '\n')) != NULL) { // strchr scans the C string __s for the first occurrence of character (char)__c and returns a pointer to that position, or NULL if not found
        *newline = '\0';                // Temporarily terminate the current message
        char line[BUFFER_SIZE * 2];
        strcpy(line, s->tcp_buf[ni]);

        // Calculate chunk size and shift remaining bytes left
        int chunk_len = (newline - s->tcp_buf[ni]) + 1;
        s->tcp_buf_len[ni] -= chunk_len;
        memmove(s->tcp_buf[ni], newline + 1, s->tcp_buf_len[ni] + 1);

        if (strlen(line) == 0) continue; // Skip processing if the line contains no text data

        // Drop lines that exceed the expected size for each command type, or are unknown
        if (strncmp(line, "NEIGHBOR ", 9) == 0) {
            if (strlen(line) > 11) continue;  // "NEIGHBOR id"
        } else if (strncmp(line, "ROUTE ", 6) == 0) {
            if (strlen(line) > 14) continue;  // "ROUTE dest hops"
        } else if (strncmp(line, "COORD ", 6) == 0) {
            if (strlen(line) > 8)  continue;  // "COORD dest"
        } else if (strncmp(line, "UNCOORD ", 8) == 0) {
            if (strlen(line) > 10) continue;  // "UNCOORD dest"
        } else if (strncmp(line, "CHAT ", 5) == 0) {
            if (strlen(line) > 140) continue; // "CHAT origin dest msg"
        } else {
            continue; // Unknown command, discard
        }

        char incoming_id[3], dest_id[3], origin[3], msg[129];
        int n;

        // Standard protocol parsing
        if (sscanf(line, "NEIGHBOR %2s", incoming_id) == 1 && parse_node_id(incoming_id) != -1) {
            strcpy(s->neighbor_ids[ni], incoming_id);
            if (s->monitor) printf("Accepted incoming edge from %s.\n", incoming_id);
            send_known_routes(s, ni);
        } else if (sscanf(line, "ROUTE %2s %d", dest_id, &n) == 2) {
            handle_route(s, ni, dest_id, n);
        } else if (sscanf(line, "COORD %2s", dest_id) == 1) {
            handle_coord(s, ni, dest_id); 
        } else if (sscanf(line, "UNCOORD %2s", dest_id) == 1) {
            handle_uncoord(s, ni, dest_id);
        } else if (sscanf(line, "CHAT %2s %2s %128[^\n]", origin, dest_id, msg) == 3) {
            handle_chat(s, origin, dest_id, msg);
        }
    }

    // A full buffer without a newline is longer than any valid message, so discard it
    if (s->tcp_buf_len[ni] >= (int)sizeof(s->tcp_buf[ni]) - 1) {
        s->tcp_buf[ni][0] = '\0';
        s->tcp_buf_len[ni] = 0;
    }
}

// Drop the route found so far during a coordination, because neighbor ni no longer has it.
// Another neighbor may have offered a longer route that we ignored, so ask them all again.
static void forget_candidate(NodeState *s, int dest, int ni) {
    char out_buf[BUFFER_SIZE];

    s->rt.dist[dest] = INF;
    s->rt.succ[dest] = -1;

    sprintf(out_buf, "COORD %02d\n", dest);
    for (int i = 0; i < s->num_neighbors; i++) {
        if (i == ni) continue;
        s->rt.coord[dest][i]++;
        if (s->monitor) printf("[COORD %02d sent to %s]\n", dest, s->neighbor_ids[i]);
        write(s->neighbors[i], out_buf, strlen(out_buf));
    }
}

void handle_neighbor_down(NodeState *s, int ni) {
    char out_buf[BUFFER_SIZE];

    for (int dest = 0; dest < MAX_NODES; dest++) {
        s->rt.coord[dest][ni] = 0; // Clear any pending COORD state from the failed neighbor

        if (s->rt.state[dest] == FORWARDING && s->rt.succ[dest] == ni && s->rt.dist[dest] != INF) {
            printf("Neighbor %s was the successor for destination %02d. Entering COORDINATION state.\n", s->neighbor_ids[ni], dest);
            s->rt.state[dest]      = COORDINATION;
            s->rt.dist[dest]       = INF;
            s->rt.succ[dest]       = -1;
            s->rt.succ_coord[dest] = -1;

            sprintf(out_buf, "COORD %02d\n", dest);
            for (int i = 0; i < s->num_neighbors; i++) {
                if (i == ni) continue;
                s->rt.coord[dest][i] = 1;
                if (s->monitor) printf("[COORD %02d sent to %s]\n", dest, s->neighbor_ids[i]);
                write(s->neighbors[i], out_buf, strlen(out_buf));
            }

            // No one to wait for, transition back to FORWARDING immediately
            int all_synced = 1;
            for (int i = 0; i < s->num_neighbors; i++) {
                if (i == ni) continue;
                if (s->rt.coord[dest][i] != 0) { all_synced = 0; break; }
            }
            if (all_synced) s->rt.state[dest] = FORWARDING;

        } else if (s->rt.state[dest] == COORDINATION) {
            if (s->rt.succ_coord[dest] == ni) s->rt.succ_coord[dest] = -1;
            if (s->rt.succ[dest] == ni) forget_candidate(s, dest, ni);

            // Check if ni was the last pending reply, i.e coordination is complete
            int all_synced = 1;
            for (int k = 0; k < s->num_neighbors; k++) {
                if (k == ni) continue;
                if (s->rt.coord[dest][k] != 0) { 
                    all_synced = 0;
                    break;
                }
            }

            if (all_synced) {
                s->rt.state[dest] = FORWARDING;

                if (s->rt.dist[dest] != INF) {
                    sprintf(out_buf, "ROUTE %02d %d\n", dest, s->rt.dist[dest]);
                    for (int k = 0; k < s->num_neighbors; k++) {
                        if (k == ni) continue;
                        if (s->monitor) printf("[ROUTE %02d %d sent to %s]\n", dest, s->rt.dist[dest], s->neighbor_ids[k]);
                        write(s->neighbors[k], out_buf, strlen(out_buf));
                    }
                }

                if (s->rt.succ_coord[dest] != -1 && s->rt.succ_coord[dest] != ni && s->rt.succ_coord[dest] < s->num_neighbors) {
                    sprintf(out_buf, "UNCOORD %02d\n", dest);
                    if (s->monitor) printf("[UNCOORD %02d sent to %s]\n", dest, s->neighbor_ids[s->rt.succ_coord[dest]]);
                    write(s->neighbors[s->rt.succ_coord[dest]], out_buf, strlen(out_buf));
                }
            }
        }
    }
}

void handle_route(NodeState *s, int ni, const char *dest_id, int n) {
    int dest = parse_node_id(dest_id);
    if (dest == -1 || n < 0) return;
    int candidate = n + 1;
    char out_buf[BUFFER_SIZE];

    s->announced[dest] = 1;

    if (s->monitor) printf("[ROUTE %s %d from %s]\n", dest_id, n, s->neighbor_ids[ni]);

    if (candidate < s->rt.dist[dest]) {
        s->rt.dist[dest] = candidate; // Update distance to destination
        s->rt.succ[dest] = ni;        // Update next hop to the neighbor that sent the better route

        if (s->rt.state[dest] == FORWARDING) {
            sprintf(out_buf, "ROUTE %02d %d\n", dest, candidate);
            for (int i = 0; i < s->num_neighbors; i++) {
                if (s->monitor) printf("[ROUTE %02d %d sent to %s]\n", dest, candidate, s->neighbor_ids[i]);
                write(s->neighbors[i], out_buf, strlen(out_buf));
            }
        }
    }
}

void handle_coord(NodeState *s, int ni, const char *dest_id) {
    int dest = parse_node_id(dest_id);
    if (dest == -1) return;
    char out_buf[BUFFER_SIZE];

    if (s->monitor) printf("[COORD %s from %s]\n", dest_id, s->neighbor_ids[ni]);

    if (s->rt.state[dest] == COORDINATION) {
        if (ni == s->rt.succ[dest]) forget_candidate(s, dest, ni);
        sprintf(out_buf, "UNCOORD %02d\n", dest);
        write(s->neighbors[ni], out_buf, strlen(out_buf));
    } else if (s->rt.state[dest] == FORWARDING && ni != s->rt.succ[dest]) {
        sprintf(out_buf, "ROUTE %02d %d\nUNCOORD %02d\n", dest, s->rt.dist[dest], dest);
        write(s->neighbors[ni], out_buf, strlen(out_buf));
    } else if (s->rt.state[dest] == FORWARDING && ni == s->rt.succ[dest]) {
        s->rt.state[dest] = COORDINATION;
        s->rt.succ_coord[dest] = s->rt.succ[dest];
        s->rt.dist[dest] = INF;
        s->rt.succ[dest] = -1;

        sprintf(out_buf, "COORD %02d\n", dest);
        for (int k = 0; k < s->num_neighbors; k++) {
            s->rt.coord[dest][k] = 1;
            if (s->monitor) printf("[COORD %02d sent to %s]\n", dest, s->neighbor_ids[k]);
            write(s->neighbors[k], out_buf, strlen(out_buf));
        }
    }
}

void handle_uncoord(NodeState *s, int ni, const char *dest_id) {
    int dest = parse_node_id(dest_id);
    if (dest == -1) return;
    char out_buf[BUFFER_SIZE];

    if (s->monitor) printf("[UNCOORD %s from %s]\n", dest_id, s->neighbor_ids[ni]);

    // Each UNCOORD answers one COORD that we sent to this neighbor
    if (s->rt.state[dest] == COORDINATION && s->rt.coord[dest][ni] > 0) {
        s->rt.coord[dest][ni]--;
    }

    int all_synced = 1;
    for (int k = 0; k < s->num_neighbors; k++) {
        if (s->rt.coord[dest][k] != 0) {
            all_synced = 0;
            break;
        }
    }

    // Send ROUTE and UNCOORD only when all connected neighbors have sent their UNCOORD (all rt->coord[dest][k] are 0)
    if (all_synced && s->rt.state[dest] == COORDINATION) {
        s->rt.state[dest] = FORWARDING;

        if (s->rt.dist[dest] != INF) {
            sprintf(out_buf, "ROUTE %02d %d\n", dest, s->rt.dist[dest]);
            for (int k = 0; k < s->num_neighbors; k++) {
                if (s->monitor) printf("[ROUTE %02d %d sent to %s]\n", dest, s->rt.dist[dest], s->neighbor_ids[k]);
                write(s->neighbors[k], out_buf, strlen(out_buf));
            }
        }

        if (s->rt.succ_coord[dest] != -1 && s->rt.succ_coord[dest] < s->num_neighbors) { // Send UNCOORD only if triggered by a neighbor still present in the active set
            sprintf(out_buf, "UNCOORD %02d\n", dest);
            if (s->monitor) printf("[UNCOORD %02d sent to %s]\n", dest, s->neighbor_ids[s->rt.succ_coord[dest]]);
            write(s->neighbors[s->rt.succ_coord[dest]], out_buf, strlen(out_buf));
        }
    }
}

void handle_chat(NodeState *s, const char *origin, const char *dest_id, const char *msg) {
    int dest = parse_node_id(dest_id);
    if (dest == -1) return;
    int myid = atoi(s->id);
    char out_buf[BUFFER_SIZE];

    if (dest == myid) {
        // Message has reached its destination
        printf("Message from %s: %s\n", origin, msg);
    } else {
        // Forward to next hop
        if (s->rt.dist[dest] == INF || s->rt.succ[dest] == -1) {
            printf("No route to %s, dropping message.\n", dest_id);
            return;
        }
        sprintf(out_buf, "CHAT %s %s %s\n", origin, dest_id, msg);
        if (write(s->neighbors[s->rt.succ[dest]], out_buf, strlen(out_buf)) == -1)
            perror("handle_chat write error");
    }
}

void register_req(NodeState *s, int tid) {
    for (int i = 0; i < MAX_PENDING; i++) {
        if (!s->pending[i].active) {
            s->pending[i].tid = tid;
            s->pending[i].send_time = time(NULL);
            s->pending[i].active = 1;
            return;
        }
    }
    printf("Warning: Pending request queue full.\n");
}

void handle_timers(NodeState *s) {
    time_t now = time(NULL);
    for (int i = 0; i < MAX_PENDING; i++) {
        if (s->pending[i].active && (now - s->pending[i].send_time >= 5)) {
            printf("Error: Server communication timeout for transaction %03d.\n", s->pending[i].tid);
            s->pending[i].active = 0;
        }
    }
}
