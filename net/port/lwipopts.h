// lwipopts.h - Which parts of lwIP we want, and how much memory they get
//
// What isn't here has lwIP's own default, which is in lwip/opt.h.

#ifndef LWIPOPTS_H
#define LWIPOPTS_H

// Our tasks call lwIP's basic functions directly, one at a time (net_lock() in net.c). So it
// needs no threads and locks of its own, and we don't use its sockets.
#define NO_SYS                      1
#define SYS_LIGHTWEIGHT_PROT        0
#define LWIP_NETCONN                0
#define LWIP_SOCKET                 0

#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define LWIP_ARP                    1
#define LWIP_ICMP                   1       // Answers ping
#define LWIP_RAW                    1       // For programs that send pings
#define LWIP_UDP                    1
#define LWIP_TCP                    1
#define LWIP_DHCP                   1       // Get an address from the network
#define LWIP_DHCP_DOES_ACD_CHECK    0       // Asking if it is really free takes seconds
#define LWIP_DNS                    1       // Only remembers which servers DHCP told us
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_STATUS_CALLBACK  1       // Tell net.c about a new address

// Connections from this system to itself (127.0.0.1)
#define LWIP_HAVE_LOOPIF            1
#define LWIP_NETIF_LOOPBACK         1
#define LWIP_LOOPBACK_MAX_PBUFS     256

// Memory. The heap is for data that we send, and for what came in by UDP.
#define MEM_ALIGNMENT               16
#define MEM_SIZE                    (4 * 1024 * 1024)
extern void *net_heap;
#define LWIP_RAM_HEAP_POINTER       net_heap
#define PBUF_POOL_SIZE              512     // Received frames
#define MEMP_NUM_PBUF               512
#define MEMP_NUM_TCP_PCB            128     // Connections, also those that are just ending
#define MEMP_NUM_TCP_PCB_LISTEN     64
#define MEMP_NUM_UDP_PCB            64
#define MEMP_NUM_RAW_PCB            16
#define MEMP_NUM_TCP_SEG            4096
#define MEMP_NUM_REASSDATA          16
#define MEMP_NUM_FRAG_PBUF          128
#define IP_REASS_MAX_PBUFS          128

// TCP. What fits in a frame, and how much can be on its way
#define TCP_MSS                     1460
#define TCP_WND                     (44 * TCP_MSS)
#define TCP_SND_BUF                 (44 * TCP_MSS)
#define TCP_SND_QUEUELEN            256
#define TCP_LISTEN_BACKLOG          1
#define LWIP_TCP_KEEPALIVE          1
#define LWIP_TCP_SACK_OUT           1
#define SO_REUSE                    1
#define SO_REUSE_RXTOALL            1

#define LWIP_STATS                  0

#endif // LWIPOPTS_H
