// net.h - The network: lwIP, which does TCP/IP, and what connects it to the rest of the kernel
//
// If the kernel is built with NETWORK=no, all of this is there but does nothing.

#ifndef NET_H
#define NET_H

#include "syscall.h"

// Start it. If there is an adapter, wait a moment for an address, and print it. Later, adapters
// can come and go. Only for task 0 while the system starts, after usb_init().
void net_init(void);

// For the network_info system call. Returns 0, or an error.
int net_get_info(network_info_t *info);

#endif // NET_H
