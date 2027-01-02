// net_none.c - Instead of the network, if the kernel is built with NETWORK=no

#include "net.h"

void net_init(void) { }

int net_get_info(network_info_t *info) {
    (void)info;
    return ERR_NO_NETWORK;
}
