#include "OWR.h"

int main(int argc, char *argv[]) {
    // Validate command-line arguments: IP and TCP port are mandatory.
    if (argc < 3 || argc > 5) {
        printf("Usage: %s <IP> <TCP_PORT> [REG_IP REG_UDP]\n", argv[0]);
        return 1;
    }

    // Default to faculty server if registration parameters are omitted.
    char *regIP = (argc >= 4) ? argv[3] : "193.136.138.142";
    char *regUDP = (argc == 5) ? argv[4] : "59000";

    // Initialize node state with provided IP and TCP port.
    NodeState s;
    memset(&s, 0, sizeof(NodeState));
    strncpy(s.ip, argv[1], 15);
    strncpy(s.tcp_port, argv[2], 5);
    
    /* ---------------------------------------------------------
       1. UDP SOCKET SETUP: For Node-to-Server Communication
       --------------------------------------------------------- */
    setup_udp(&s, regIP, regUDP);

    /* ---------------------------------------------------------
       2. TCP LISTENING SOCKET SETUP: For Inbound Peer Edges
       --------------------------------------------------------- */
    setup_tcp(&s);

    /* ---------------------------------------------------------
       3. STATE & MULTIPLEXING INITIALIZATION
       --------------------------------------------------------- */

    // A neighbor can vanish while we write to it. Without this, SIGPIPE kills the node.
    signal(SIGPIPE, SIG_IGN);

    srand(time(NULL)); // Seed for transaction ID (tid) generation

    init_routing_state(&s.rt);

    fd_set readfds;
    int maxfd;
    char pending_net[4] = "", pending_id[3] = "";

    /*  ---------------------------------------------------------
        4. MAIN EVENT LOOP: Uses select() to multiplex between:
           - STDIN for user commands
           - UDP socket for server responses
           - TCP listening socket for new peer connections
           - Active TCP sockets for incoming messages from neighbors
        --------------------------------------------------------- */

    while(1) {
        struct timeval tv;
        tv.tv_sec = 1; // 1-second timeout for select to allow periodic timer checks
        tv.tv_usec = 0;

        FD_ZERO(&readfds);
        FD_SET(STDIN_FILENO, &readfds);       // Monitor user keyboard input
        FD_SET(s.udp_fd, &readfds);           // Monitor Node Server responses
        FD_SET(s.tcp_listen_fd, &readfds);    // Monitor new peer connections
        
        maxfd = (s.udp_fd > s.tcp_listen_fd) ? s.udp_fd : s.tcp_listen_fd;

        // Add all active neighbor sockets to the monitored set.
        for (int i = 0; i < s.num_neighbors; i++) {
            FD_SET(s.neighbors[i], &readfds);
            if (s.neighbors[i] > maxfd) maxfd = s.neighbors[i];
        }

        // Block until one or more descriptors are ready for I/O.
        if (select(maxfd + 1, &readfds, NULL, NULL, &tv) < 0) {
            if (errno == EINTR) continue;
            break;
        }

        /* ---------------------------------------------------------
           EVENT: USER INPUT (STDIN)
           --------------------------------------------------------- */
        if (FD_ISSET(STDIN_FILENO, &readfds)) {
            if (!handle_stdin(&s, pending_net, pending_id)) break;  // Always returns 1 unless exit command is issued
        }

        /* ---------------------------------------------------------
           EVENT: INCOMING UDP DATA (From Node Server)
           --------------------------------------------------------- */
        if (FD_ISSET(s.udp_fd, &readfds)) {
            handle_udp(&s, pending_net, pending_id);
        }

        /* ---------------------------------------------------------
           EVENT: NEW INBOUND TCP CONNECTION
           --------------------------------------------------------- */
        if (FD_ISSET(s.tcp_listen_fd, &readfds)) {
            handle_new_tcp_connection(&s);
        }

        /* ---------------------------------------------------------
        EVENT: DATA FROM ESTABLISHED EDGES
        --------------------------------------------------------- */
        for (int i = 0; i < s.num_neighbors; i++) {
            if (FD_ISSET(s.neighbors[i], &readfds)) { 
                handle_tcp_data(&s, &i);
            }
        }

        handle_timers(&s);
    }
    
    /* ---------------------------------------------------------
       CLEANUP: Release all descriptors
       --------------------------------------------------------- */
    close(s.udp_fd); close(s.tcp_listen_fd);
    for (int i = 0; i < s.num_neighbors; i++) close(s.neighbors[i]);
    return 0;
}