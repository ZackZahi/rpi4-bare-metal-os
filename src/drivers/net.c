// net.c - Connects lwIP to the network adapter (ethernet.h) and to the rest of the kernel
//
// lwIP is a library: it only does something when we call it, and isn't made to be called by several
// tasks at once. So there is one mutex around all of it: net_lock(). Two kinds of tasks use it:
//   - The network task gives lwIP the frames that have arrived, and calls it when something
//     is due by time, such as sending a packet again that got no answer.
//   - Programs, in their system calls. What they send, lwIP hands to the adapter right away.
//
// What the system sends to itself stays in a list in lwIP until net_unlock() delivers it.

#include "net.h"
#include "ethernet.h"
#include "fs.h"
#include "memory.h"
#include "net_lock.h"
#include "socket.h"
#include "sync.h"
#include "task.h"
#include "timer.h"
#include "uart.h"

#include "lwip/init.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/netif.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"

#define MAX_FRAMES  16          // In one go. Then others can have the mutex.
#define LONGEST_MS  250         // Programs can start things that are due earlier than we know
#define PATH_SERVERS "/etc/resolv.conf"     // Where the C library looks for the name servers

void *net_heap;
static int works;
static struct netif ethernet;
static mutex_t net_mutex = MUTEX_INIT;
int net_changed, net_full;
static unsigned int current_adapter;        // From ethernet_status(). 0 = none.
static unsigned int new_addresses, servers_written;     // How many there were

void net_lock(void) {
    mutex_lock(&net_mutex);
    socket_sweep();
}

void net_unlock(void) {
    netif_poll_all();
    int changed = net_changed;
    net_changed = 0;
    mutex_unlock(&net_mutex);
    if (changed) event_signal(&io_event);
}

// ---- What lwIP needs ----

u32_t sys_now(void) {
    return timer_get_us() / 1000;
}

// Hard to guess from outside, but not good enough for secrets: the kernel has no source of
// real random numbers. This is the "splitmix64" generator.
unsigned int net_random(void) {
    static unsigned long state;
    state = (state ^ timer_get_ticks()) + 0x9E3779B97F4A7C15;
    unsigned long x = state;
    x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9;
    x = (x ^ x >> 27) * 0x94D049BB133111EB;
    return x ^ x >> 31;
}

void net_bug(const char *message) {
    uart_lock();
    uart_puts("[net] BUG: ");
    uart_puts(message);
    uart_puts("\n");
    uart_unlock();
    while (1) asm volatile("brk #0");
}

void *memmove(void *to, const void *from, unsigned long size) {
    unsigned char *t = to;
    const unsigned char *f = from;
    if (t <= f || t >= f + size) {
        while (size--) *t++ = *f++;
    } else {
        while (size--) t[size] = f[size];
    }
    return to;
}

int memcmp(const void *a, const void *b, unsigned long size) {
    const unsigned char *x = a, *y = b;
    for (; size; size--, x++, y++)
        if (*x != *y) return *x - *y;
    return 0;
}

unsigned long strlen(const char *text) {
    unsigned long length = 0;
    while (text[length]) length++;
    return length;
}

int strncmp(const char *a, const char *b, unsigned long size) {
    for (; size; size--, a++, b++)
        if (*a != *b || !*a) return (unsigned char)*a - (unsigned char)*b;
    return 0;
}

int strcmp(const char *a, const char *b) {
    return strncmp(a, b, ~0UL);
}

int atoi(const char *text) {
    int number = 0;
    while (*text >= '0' && *text <= '9') number = number * 10 + *text++ - '0';
    return number;
}

// ---- The adapter ----

// lwIP wants to send a frame. It can be in several pieces.
static err_t send_frame(struct netif *netif, struct pbuf *frame) {
    if (frame->tot_len > ETHERNET_FRAME_MAX) return ERR_BUF;
    void *buffer = ethernet_send_buffer();
    if (!buffer) {
        net_full = current_adapter != 0;
        return ERR_MEM;
    }
    pbuf_copy_partial(frame, buffer, frame->tot_len, 0);
    ethernet_send(frame->tot_len);
    return ERR_OK;
}

static err_t init_ethernet(struct netif *netif) {
    netif->name[0] = 'e';
    netif->name[1] = 'n';
    netif->hostname = "rpi4";
    netif->output = etharp_output;
    netif->linkoutput = send_frame;
    netif->mtu = 1500;
    netif->hwaddr_len = 6;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    return ERR_OK;
}

static void address_changed(struct netif *netif) {
    if (!ip4_addr_isany(netif_ip4_addr(netif))) new_addresses++;
}

// The adapter or its cable may have changed
static void check_adapter(void) {
    ethernet_status_t status;
    ethernet_status(&status);
    if (status.adapter != current_adapter) {
        current_adapter = status.adapter;
        netif_set_link_down(&ethernet);
        dhcp_stop(&ethernet);           // Forgets the address too
        if (status.adapter) {
            for (int i = 0; i < 6; i++) ethernet.hwaddr[i] = status.mac[i];
            dhcp_start(&ethernet);
        }
    }
    // With the address still there, connections survive when the cable is out for a moment.
    // When it is back, lwIP asks if we can keep the address.
    if (status.link && !netif_is_link_up(&ethernet)) netif_set_link_up(&ethernet);
    if (!status.link && netif_is_link_up(&ethernet)) netif_set_link_down(&ethernet);
}

// Returns 1 if there may be more
static int receive_frames(void) {
    for (int i = 0; i < MAX_FRAMES; i++) {
        unsigned int size;
        const void *data = ethernet_receive(&size);
        if (!data) return 0;
        struct pbuf *frame = pbuf_alloc(PBUF_RAW, size, PBUF_POOL);
        // Without memory it is lost, as it can be anywhere on the way
        if (frame) pbuf_take(frame, data, size);
        ethernet_done();
        if (frame && ethernet.input(frame, &ethernet) != ERR_OK) pbuf_free(frame);
    }
    return 1;
}

// ---- The network task ----

static int add_address(char *text, int used, const ip4_addr_t *address) {
    static const char start[] = "nameserver ";
    memcpy(text + used, start, sizeof(start) - 1);
    used += sizeof(start) - 1;
    ip4addr_ntoa_r(address, text + used, 16);
    while (text[used]) used++;
    text[used++] = '\n';
    return used;
}

// Without net_lock(), because the file system can take long
static void write_servers(void) {
    char text[DNS_MAX_SERVERS * 32];
    int used = 0;
    net_lock();
    unsigned int count = new_addresses;
    for (int i = 0; i < DNS_MAX_SERVERS && !ip4_addr_isany(netif_ip4_addr(&ethernet)); i++)
        if (!ip_addr_isany(dns_getserver(i))) used = add_address(text, used, dns_getserver(i));
    net_unlock();
    if (used) fs_write(PATH_SERVERS, text, used);
    servers_written = count;
}

// The adapter has sent some of what was waiting
static void go_on_sending(void) {
    if (!net_full || (current_adapter && !ethernet_send_buffer())) return;
    net_full = 0;
    net_changed = 1;
    tcp_txnow();
}

static void net_loop(void) {
    while (1) {
        unsigned int seen = ethernet_event.count;
        net_lock();
        check_adapter();
        int more = receive_frames();
        go_on_sending();
        sys_check_timeouts();
        unsigned int sleep = sys_timeouts_sleeptime();
        net_unlock();
        if (servers_written != new_addresses) write_servers();
        if (!more) event_wait(&ethernet_event, seen, sleep < LONGEST_MS ? sleep : LONGEST_MS);
    }
}

void net_init(void) {
    static task_t task;
    unsigned int pages = (MEM_SIZE + 2 * PAGE_SIZE) / PAGE_SIZE;
    net_heap = page_alloc_n(pages);
    if (!net_heap) {
        uart_puts("Not enough memory for the network\n");
        return;
    }
    net_lock();
    lwip_init();
    netif_add_noaddr(&ethernet, 0, init_ethernet, ethernet_input);
    netif_set_default(&ethernet);
    netif_set_status_callback(&ethernet, address_changed);
    netif_set_up(&ethernet);
    check_adapter();
    net_unlock();
    works = 1;
    task.urgent = 1;            // Or a few busy programs would make everything wait for 0.1 s
    task_start_service(&task, net_loop, "net");

    if (!current_adapter) return;
    uart_puts("Asking the network for an address...\n  ");
    for (int i = 0; i < 300 && !*(volatile unsigned int *)&servers_written; i++) task_sleep(10);
    char text[16];
    net_lock();
    ip4addr_ntoa_r(netif_ip4_addr(&ethernet), text, sizeof(text));
    net_unlock();
    uart_puts(servers_written ? text : "No answer yet. It keeps trying");
    uart_puts("\n");
}

int net_get_info(network_info_t *info) {
    if (!works) return ERR_NO_NETWORK;
    ethernet_status_t status;
    ethernet_status(&status);
    memset(info, 0, sizeof(*info));     // Also the gaps between the fields
    info->adapter = status.adapter != 0;
    info->link = status.link;
    for (int i = 0; i < 6; i++) info->mac[i] = status.mac[i];
    info->received = status.received;
    info->sent = status.sent;
    info->received_bytes = status.received_bytes;
    info->sent_bytes = status.sent_bytes;
    info->errors = status.errors;
    net_lock();
    info->ip = lwip_ntohl(netif_ip4_addr(&ethernet)->addr);
    info->mask = lwip_ntohl(netif_ip4_netmask(&ethernet)->addr);
    info->router = lwip_ntohl(netif_ip4_gw(&ethernet)->addr);
    for (int i = 0; i < NAME_SERVERS && i < DNS_MAX_SERVERS; i++)
        info->name_server[i] = lwip_ntohl(dns_getserver(i)->addr);
    net_unlock();
    return 0;
}
