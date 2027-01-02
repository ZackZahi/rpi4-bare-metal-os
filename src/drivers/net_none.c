// net_none.c - Instead of the network, if the kernel is built with NETWORK=no

#include "net.h"
#include "socket.h"

void net_init(void) { }

int net_get_info(network_info_t *info) {
    (void)info;
    return ERR_NO_NETWORK;
}

// There are no sockets, so nobody can call the others
int socket_open(unsigned long kind) { (void)kind; return ERR_NO_NETWORK; }
int socket_accept(socket_t *socket) { (void)socket; return ERR_NO_NETWORK; }
int socket_bind(socket_t *s, unsigned long a) { (void)s; (void)a; return ERR_NO_NETWORK; }
int socket_connect(socket_t *s, unsigned long a) { (void)s; (void)a; return ERR_NO_NETWORK; }
int socket_listen(socket_t *s, unsigned long b) { (void)s; (void)b; return ERR_NO_NETWORK; }
long socket_send(socket_t *s, unsigned long b, unsigned long n, unsigned long a) {
    (void)s; (void)b; (void)n; (void)a;
    return ERR_NO_NETWORK;
}
long socket_receive(socket_t *s, unsigned long b, unsigned long n, receive_info_t *i) {
    (void)s; (void)b; (void)n; (void)i;
    return ERR_NO_NETWORK;
}
int socket_get_info(socket_t *s, socket_info_t *i) { (void)s; (void)i; return ERR_NO_NETWORK; }
long socket_option(socket_t *s, unsigned long o, long v) {
    (void)s; (void)o; (void)v;
    return ERR_NO_NETWORK;
}
int socket_ready(socket_t *socket) { (void)socket; return 0; }
void socket_close(socket_t *socket) { (void)socket; }
