// socket.c - Sockets for programs (see socket.h), made with lwIP
//
// lwIP calls us back when something arrives or changes. That only happens while someone holds
// net_lock(), so that protects everything in here too. What has arrived is kept here until the
// program reads it.
//
// For TCP, that is a ring of bytes, which is as big as what the other side may send before we say that we
// have read it. So there is always room. lwIP has the connection itself, and that can end before or
// after the socket: socket->tcp is 0 as soon as lwIP is done with it, or has to finish it alone.

#include "socket.h"
#include "ethernet.h"
#include "fs.h"
#include "memory.h"
#include "net_lock.h"
#include "smp.h"
#include "vm.h"

#include "lwip/inet_chksum.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"

#define RING_PAGES      ((TCP_WND + PAGE_SIZE - 1) / PAGE_SIZE)
#define RING_SIZE       (RING_PAGES * PAGE_SIZE)
#define MAX_PACKETS     64              // That wait to be read, for UDP and ICMP
#define MAX_BYTES       (256 * 1024)    // In those
#define MAX_UDP         65507
#define ICMP_ECHO_REQUEST 8

typedef struct {
    struct pbuf *data;
    unsigned long from;
} packet_t;

struct socket {
    int kind;                   // SOCKET_...
    int state;                  // SOCKET_IS_...
    int error;                  // ERR_... that the program doesn't know about yet, or 0
    struct tcp_pcb *tcp;        // lwIP's side of it. One of these three.
    struct udp_pcb *udp;
    struct raw_pcb *icmp;
    unsigned long local, remote;    // Addresses, once there is no lwIP side any more
    int options[SOCKET_OPTIONS];

    unsigned char *ring;        // TCP: what came in
    int received_end;           // The other side has said that it sends no more
    int sent_end;               // And so have we
    int ignore_input;

    packet_t *packets;          // UDP and ICMP: a ring too
    unsigned int first;         // Of the packets or bytes
    unsigned int count;
    unsigned int bytes;         // In the packets

    struct socket *accepted;    // For one that listens: new connections, the oldest first
    struct socket *next;        // In that list, or in the one below
};

static spinlock_t closed_lock = SPINLOCK_INIT;
static socket_t *closed;        // For socket_sweep()
static unsigned char piece[16384] __attribute__((aligned(16)));

static unsigned long make_address(const ip_addr_t *ip, unsigned int port) {
    return (unsigned long)lwip_ntohl(ip_addr_get_ip4_u32(ip)) << 16 | port;
}

static ip_addr_t address_ip(unsigned long address) {
    ip_addr_t ip;
    ip_addr_set_ip4_u32(&ip, lwip_htonl(address >> 16));
    return ip;
}

// As on other systems, 0.0.0.0 means this computer if it is where something goes to
static unsigned long destination(unsigned long address) {
    return address >> 16 ? address : 0x7F000001UL << 16 | address;
}

static int to_error(err_t error) {
    switch (error) {
        case ERR_OK:        return 0;
        case ERR_MEM:
        case ERR_BUF:
        case ERR_WOULDBLOCK:
        case ERR_INPROGRESS: return ERR_WAIT;
        case ERR_RTE:       return ERR_NO_ROUTE;
        case ERR_USE:       return ERR_ADDRESS_USED;
        case ERR_ALREADY:
        case ERR_ISCONN:    return ERR_CONNECTED;
        case ERR_CONN:
        case ERR_CLSD:      return ERR_NOT_CONNECTED;
        case ERR_RST:       return ERR_RESET;
        case ERR_ABRT:      return ERR_NO_ANSWER;
        default:            return ERR_ARGUMENT;
    }
}

// ---- TCP: what lwIP tells us ----

static void remember_addresses(socket_t *socket) {
    socket->local = make_address(&socket->tcp->local_ip, socket->tcp->local_port);
    socket->remote = make_address(&socket->tcp->remote_ip, socket->tcp->remote_port);
}

// lwIP finishes this connection without us
static void let_go(socket_t *socket) {
    struct tcp_pcb *tcp = socket->tcp;
    remember_addresses(socket);
    tcp_arg(tcp, 0);
    if (socket->state == SOCKET_IS_LISTENING) {
        tcp_accept(tcp, 0);
    } else {
        tcp_recv(tcp, 0);
        tcp_sent(tcp, 0);
        tcp_err(tcp, 0);
    }
    socket->tcp = 0;
}

static err_t on_receive(void *arg, struct tcp_pcb *tcp, struct pbuf *data, err_t error) {
    socket_t *socket = arg;
    net_changed = 1;
    if (!data) {
        socket->received_end = 1;
        if (socket->sent_end) let_go(socket);
        return ERR_OK;
    }
    unsigned int size = data->tot_len;
    if (socket->ignore_input) {
        tcp_recved(tcp, size);
    } else {
        if (size > RING_SIZE - socket->count) return ERR_MEM;   // Can't be. lwIP keeps it then.
        unsigned int start = (socket->first + socket->count) % RING_SIZE;
        unsigned int part = size < RING_SIZE - start ? size : RING_SIZE - start;
        pbuf_copy_partial(data, socket->ring + start, part, 0);
        if (part < size) pbuf_copy_partial(data, socket->ring, size - part, part);
        socket->count += size;
    }
    pbuf_free(data);
    return ERR_OK;
}

static err_t on_sent(void *arg, struct tcp_pcb *tcp, u16_t size) {
    net_changed = 1;            // There is room for more
    return ERR_OK;
}

// The connection is gone, and lwIP has freed its side
static void on_error(void *arg, err_t error) {
    socket_t *socket = arg;
    net_changed = 1;
    // The addresses were noted when it was connected
    socket->tcp = 0;
    if (error == ERR_CLSD) {
        socket->received_end = 1;
        return;
    }
    int refused = socket->state == SOCKET_IS_CONNECTING && error == ERR_RST;
    socket->error = refused ? ERR_REFUSED : to_error(error);
    socket->state = SOCKET_IS_ENDED;
}

static err_t on_connected(void *arg, struct tcp_pcb *tcp, err_t error) {
    socket_t *socket = arg;
    net_changed = 1;
    socket->state = SOCKET_IS_CONNECTED;
    remember_addresses(socket);
    return ERR_OK;
}

static void set_callbacks(socket_t *socket) {
    tcp_arg(socket->tcp, socket);
    tcp_recv(socket->tcp, on_receive);
    tcp_sent(socket->tcp, on_sent);
    tcp_err(socket->tcp, on_error);
}

static socket_t *create(int kind) {
    socket_t *socket = kmalloc(sizeof(*socket));
    if (!socket) return 0;
    memset(socket, 0, sizeof(*socket));
    socket->kind = kind;
    return socket;
}

static void destroy(socket_t *socket);

static err_t on_accept(void *arg, struct tcp_pcb *tcp, err_t error) {
    socket_t *listener = arg;
    if (!listener || !tcp) return ERR_VAL;
    socket_t *socket = create(SOCKET_TCP);
    if (!socket) return ERR_MEM;
    socket->ring = page_alloc_n(RING_PAGES);
    if (!socket->ring) {
        kfree(socket);
        return ERR_MEM;         // lwIP ends the connection
    }
    socket->tcp = tcp;
    socket->state = SOCKET_IS_CONNECTED;
    for (int i = 0; i < SOCKET_OPTIONS; i++) socket->options[i] = listener->options[i];
    if (socket->options[SOCKET_NO_DELAY]) tcp_nagle_disable(tcp);
    set_callbacks(socket);
    remember_addresses(socket);
    tcp_backlog_delayed(tcp);   // It counts as waiting until the program accepts it

    socket_t **end = &listener->accepted;
    while (*end) end = &(*end)->next;
    *end = socket;
    net_changed = 1;
    return ERR_OK;
}

// ---- UDP and ICMP: what lwIP tells us ----

static void keep_packet(socket_t *socket, struct pbuf *data, unsigned long from) {
    if (socket->ignore_input || socket->count == MAX_PACKETS ||
        socket->bytes + data->tot_len > MAX_BYTES)
        return;                 // Lost, as it can be anywhere on the way
    // A copy, because the buffers for received frames are for everyone
    struct pbuf *copy = pbuf_clone(PBUF_RAW, PBUF_RAM, data);
    if (!copy) return;
    socket->packets[(socket->first + socket->count) % MAX_PACKETS] = (packet_t){ copy, from };
    socket->count++;
    socket->bytes += copy->tot_len;
    net_changed = 1;
}

static void on_udp(void *arg, struct udp_pcb *udp, struct pbuf *data, const ip_addr_t *ip,
                   u16_t port) {
    keep_packet(arg, data, make_address(ip, port));
    pbuf_free(data);
}

// The packet starts with its IP header here. Returns 0, so that lwIP still looks at it: it is the one
// that answers pings.
static u8_t on_icmp(void *arg, struct raw_pcb *icmp, struct pbuf *data, const ip_addr_t *ip) {
    socket_t *socket = arg;
    unsigned int header = (pbuf_get_at(data, 0) & 0xF) * 4;
    if (pbuf_get_at(data, header) == ICMP_ECHO_REQUEST) return 0;
    if (socket->kind == SOCKET_PING && pbuf_remove_header(data, header) != 0) return 0;
    keep_packet(socket, data, make_address(ip, 0));
    if (socket->kind == SOCKET_PING) pbuf_add_header(data, header);
    return 0;
}

// ---- Coming and going ----

int socket_open(unsigned long kind) {
    if (kind > SOCKET_RAW_ICMP) return ERR_ARGUMENT;
    net_lock();                 // From here on, we can't be killed
    int result = ERR_NO_MEMORY;
    socket_t *socket = create(kind);
    if (socket) {
        if (kind == SOCKET_TCP) {
            socket->tcp = tcp_new();
            socket->ring = page_alloc_n(RING_PAGES);
            if (socket->tcp) set_callbacks(socket);
        } else {
            socket->packets = kmalloc(MAX_PACKETS * sizeof(packet_t));
            if (kind == SOCKET_UDP) {
                socket->udp = udp_new();
                if (socket->udp) udp_recv(socket->udp, on_udp, socket);
            } else {
                socket->icmp = raw_new(IP_PROTO_ICMP);
                if (socket->icmp) raw_recv(socket->icmp, on_icmp, socket);
            }
        }
        if ((socket->tcp && socket->ring) || ((socket->udp || socket->icmp) && socket->packets))
            result = fs_open_socket(socket);
        if (result < 0) destroy(socket);
    }
    net_unlock();
    return result;
}

static void destroy(socket_t *socket) {
    while (socket->accepted) {  // Connections that the program never heard of
        socket_t *other = socket->accepted;
        socket->accepted = other->next;
        other->options[SOCKET_ABORT] = 1;
        destroy(other);
    }
    if (socket->tcp) {
        struct tcp_pcb *tcp = socket->tcp;
        let_go(socket);
        // If there is something that the program hasn't read, lwIP tells the other side that
        // it was lost. Otherwise it sends the rest of our data first, and then the end.
        if (socket->options[SOCKET_ABORT] && socket->state == SOCKET_IS_CONNECTED) tcp_abort(tcp);
        else if (tcp_close(tcp) != ERR_OK) tcp_abort(tcp);
    }
    if (socket->udp) udp_remove(socket->udp);
    if (socket->icmp) raw_remove(socket->icmp);
    if (socket->packets)
        for (; socket->count > 0; socket->count--, socket->first++)
            pbuf_free(socket->packets[socket->first % MAX_PACKETS].data);
    kfree(socket->packets);
    if (socket->ring) page_free_n(socket->ring, RING_PAGES);
    kfree(socket);
}

void socket_close(socket_t *socket) {
    unsigned long flags = spin_lock_irqsave(&closed_lock);
    socket->next = closed;
    closed = socket;
    spin_unlock_irqrestore(&closed_lock, flags);
    event_signal(&ethernet_event);      // The network task, if nobody else
}

void socket_sweep(void) {
    while (1) {
        unsigned long flags = spin_lock_irqsave(&closed_lock);
        socket_t *socket = closed;
        if (socket) closed = socket->next;
        spin_unlock_irqrestore(&closed_lock, flags);
        if (!socket) return;
        destroy(socket);
    }
}

// ---- Connecting ----

static int bind_locked(socket_t *socket, unsigned long address) {
    ip_addr_t ip = address_ip(address);
    if (!ip_addr_isany_val(ip) && address >> 40 != 127) {
        int ours = 0;
        struct netif *netif;
        NETIF_FOREACH(netif) ours |= ip_addr_cmp(&ip, netif_ip_addr4(netif));
        if (!ours) return ERR_NO_ADDRESS;
    }
    if (socket->udp) return to_error(udp_bind(socket->udp, &ip, address & 0xFFFF));
    if (socket->icmp) return to_error(raw_bind(socket->icmp, &ip));
    if (!socket->tcp || socket->state != SOCKET_IS_NEW || socket->tcp->local_port) return ERR_ARGUMENT;
    return to_error(tcp_bind(socket->tcp, &ip, address & 0xFFFF));
}

static int connect_locked(socket_t *socket, unsigned long address) {
    ip_addr_t ip = address_ip(destination(address));
    if (socket->udp) {
        if (!address) {
            udp_disconnect(socket->udp);
            socket->state = SOCKET_IS_NEW;
            return 0;
        }
        int error = to_error(udp_connect(socket->udp, &ip, address & 0xFFFF));
        if (!error) socket->state = SOCKET_IS_CONNECTED;
        return error;
    }
    if (socket->icmp) {
        raw_connect(socket->icmp, &ip);
        socket->state = SOCKET_IS_CONNECTED;
        return 0;
    }
    if (socket->state == SOCKET_IS_CONNECTING) return ERR_WAIT;
    if (socket->state == SOCKET_IS_CONNECTED) return ERR_CONNECTED;
    if (socket->state != SOCKET_IS_NEW || !(address & 0xFFFF)) return ERR_ARGUMENT;
    int error = to_error(tcp_connect(socket->tcp, &ip, address & 0xFFFF, on_connected));
    if (error) return error == ERR_WAIT ? ERR_NO_MEMORY : error;
    socket->state = SOCKET_IS_CONNECTING;
    remember_addresses(socket);
    return ERR_WAIT;
}

static int listen_locked(socket_t *socket, unsigned long backlog) {
    if (socket->kind != SOCKET_TCP) return ERR_ARGUMENT;
    if (backlog < 1) backlog = 1;
    if (backlog > 128) backlog = 128;
    if (socket->state == SOCKET_IS_LISTENING) {
        tcp_backlog_set(socket->tcp, backlog);
        return 0;
    }
    if (socket->state != SOCKET_IS_NEW) return ERR_ARGUMENT;
    if (!socket->tcp->local_port) {
        int error = to_error(tcp_bind(socket->tcp, IP4_ADDR_ANY, 0));
        if (error) return error;
    }
    // This gives us another, smaller pcb
    err_t error;
    struct tcp_pcb *tcp = tcp_listen_with_backlog_and_err(socket->tcp, backlog, &error);
    if (!tcp) return error == ERR_MEM ? ERR_NO_MEMORY : to_error(error);
    socket->tcp = tcp;
    socket->state = SOCKET_IS_LISTENING;
    tcp_arg(tcp, socket);
    tcp_accept(tcp, on_accept);
    page_free_n(socket->ring, RING_PAGES);      // It never gets data itself
    socket->ring = 0;
    return 0;
}

static int accept_locked(socket_t *socket) {
    if (socket->state != SOCKET_IS_LISTENING) return ERR_ARGUMENT;
    socket_t *new = socket->accepted;
    if (!new) return ERR_WAIT;
    int fd = fs_open_socket(new);
    if (fd < 0) return fd;      // It waits until the program has closed something
    socket->accepted = new->next;
    new->next = 0;
    if (new->tcp) tcp_backlog_accepted(new->tcp);
    return fd;
}

int socket_bind(socket_t *socket, unsigned long address) {
    net_lock();
    int result = bind_locked(socket, address);
    net_unlock();
    return result;
}

int socket_connect(socket_t *socket, unsigned long address) {
    net_lock();
    int result = connect_locked(socket, address);
    net_unlock();
    return result;
}

int socket_listen(socket_t *socket, unsigned long backlog) {
    net_lock();
    int result = listen_locked(socket, backlog);
    net_unlock();
    return result;
}

int socket_accept(socket_t *socket) {
    net_lock();
    int result = accept_locked(socket);
    net_unlock();
    return result;
}

// ---- Sending ----

static int take_error(socket_t *socket) {
    int error = socket->error;
    socket->error = 0;
    return error;
}

static long send_tcp(socket_t *socket, unsigned long user_buf, unsigned long size) {
    if (socket->state == SOCKET_IS_CONNECTING) return ERR_WAIT;
    if (socket->error) return take_error(socket);
    if (socket->state == SOCKET_IS_NEW || socket->state == SOCKET_IS_LISTENING)
        return ERR_NOT_CONNECTED;
    if (socket->sent_end || !socket->tcp) return ERR_PIPE;

    unsigned long done = 0;
    long result = size ? ERR_WAIT : 0;
    while (done < size) {
        unsigned long n = size - done;
        if (n > sizeof(piece)) n = sizeof(piece);
        if (n > tcp_sndbuf(socket->tcp)) n = tcp_sndbuf(socket->tcp);
        if (n == 0) break;
        if (vm_copy_from_user(piece, user_buf + done, n) != 0) {
            result = ERR_ADDRESS;
            break;
        }
        err_t error = tcp_write(socket->tcp, piece, n, TCP_WRITE_FLAG_COPY);
        if (error == ERR_MEM && n > TCP_MSS) {      // Maybe a little still fits
            n = TCP_MSS;
            error = tcp_write(socket->tcp, piece, n, TCP_WRITE_FLAG_COPY);
        }
        if (error != ERR_OK) {
            result = to_error(error);
            break;
        }
        done += n;
    }
    if (done) tcp_output(socket->tcp);
    return done ? (long)done : result;
}

static long send_packet(socket_t *socket, unsigned long user_buf, unsigned long size,
                        unsigned long address) {
    if (size > MAX_UDP) return ERR_TOO_BIG;
    if (!address && socket->state != SOCKET_IS_CONNECTED) return ERR_NOT_CONNECTED;
    struct pbuf *data = pbuf_alloc(socket->udp ? PBUF_TRANSPORT : PBUF_IP, size, PBUF_RAM);
    if (!data) return ERR_WAIT;
    long result = vm_copy_from_user(data->payload, user_buf, size);
    unsigned char *bytes = data->payload;
    if (result == 0 && socket->kind == SOCKET_PING) {
        if (size < 8) result = ERR_ARGUMENT;
        else {
            bytes[2] = bytes[3] = 0;
            u16_t sum = inet_chksum(bytes, size);
            memcpy(bytes + 2, &sum, 2);
        }
    }
    if (result == 0) {
        ip_addr_t ip = address_ip(destination(address));
        err_t error;
        if (socket->udp)
            error = address ? udp_sendto(socket->udp, data, &ip, address & 0xFFFF)
                            : udp_send(socket->udp, data);
        else
            error = address ? raw_sendto(socket->icmp, data, &ip) : raw_send(socket->icmp, data);
        result = to_error(error);
    }
    pbuf_free(data);
    return result ? result : (long)size;
}

long socket_send(socket_t *socket, unsigned long user_buf, unsigned long size,
                 unsigned long address) {
    net_lock();
    long result = socket->kind == SOCKET_TCP ? send_tcp(socket, user_buf, size)
                                             : send_packet(socket, user_buf, size, address);
    net_unlock();
    return result;
}

// ---- Receiving ----

static long receive_tcp(socket_t *socket, unsigned long user_buf, unsigned long size,
                        receive_info_t *info) {
    if (socket->state == SOCKET_IS_NEW || socket->state == SOCKET_IS_LISTENING)
        return ERR_NOT_CONNECTED;
    if (socket->count == 0) {
        if (size == 0) return 0;
        if (socket->error) return take_error(socket);
        int end = socket->received_end || socket->ignore_input || !socket->tcp;
        return end ? 0 : ERR_WAIT;
    }
    if (size > socket->count) size = socket->count;
    unsigned int part = RING_SIZE - socket->first;
    if (part > size) part = size;
    if (vm_copy_to_user(user_buf, socket->ring + socket->first, part) != 0 ||
        (part < size && vm_copy_to_user(user_buf + part, socket->ring, size - part) != 0))
        return ERR_ADDRESS;
    info->size = size;
    info->from = socket->remote;
    if (info->flags & RECEIVE_PEEK) return size;
    socket->first = (socket->first + size) % RING_SIZE;
    socket->count -= size;
    // Now the other side can send more. Not after its end: lwIP may be rid of the connection.
    if (socket->tcp) tcp_recved(socket->tcp, size);
    return size;
}

static long receive_packet(socket_t *socket, unsigned long user_buf, unsigned long size,
                           receive_info_t *info) {
    if (socket->count == 0) return socket->ignore_input ? 0 : ERR_WAIT;
    packet_t *packet = &socket->packets[socket->first % MAX_PACKETS];
    unsigned long done = 0;
    for (struct pbuf *p = packet->data; p && done < size; p = p->next) {
        unsigned long n = p->len < size - done ? p->len : size - done;
        if (n && vm_copy_to_user(user_buf + done, p->payload, n) != 0) return ERR_ADDRESS;
        done += n;
    }
    info->size = packet->data->tot_len;
    info->from = packet->from;
    if (info->flags & RECEIVE_PEEK) return done;
    socket->bytes -= packet->data->tot_len;
    socket->first = (socket->first + 1) % MAX_PACKETS;
    socket->count--;
    pbuf_free(packet->data);
    return done;                // The rest of a longer packet is lost
}

long socket_receive(socket_t *socket, unsigned long user_buf, unsigned long size,
                    receive_info_t *info) {
    net_lock();
    long result = socket->kind == SOCKET_TCP ? receive_tcp(socket, user_buf, size, info)
                                             : receive_packet(socket, user_buf, size, info);
    net_unlock();
    return result;
}

// ---- Questions and settings ----

int socket_get_info(socket_t *socket, socket_info_t *info) {
    memset(info, 0, sizeof(*info));
    net_lock();
    info->kind = socket->kind;
    info->state = socket->state;
    info->local = socket->local;
    info->remote = socket->remote;
    if (socket->tcp) {
        info->local = make_address(&socket->tcp->local_ip, socket->tcp->local_port);
        info->readable = socket->count;
    } else if (socket->udp) {
        info->local = make_address(&socket->udp->local_ip, socket->udp->local_port);
        if (socket->state == SOCKET_IS_CONNECTED) {
            info->remote = make_address(&socket->udp->remote_ip, socket->udp->remote_port);
            // It has no address of its own until it sends. This is the one that it will have.
            struct netif *netif = ip_route(&socket->udp->local_ip, &socket->udp->remote_ip);
            if (ip_addr_isany_val(socket->udp->local_ip) && netif)
                info->local |= make_address(netif_ip_addr4(netif), 0);
        }
    }
    if (socket->packets && socket->count)
        info->readable = socket->packets[socket->first % MAX_PACKETS].data->tot_len;
    net_unlock();
    return 0;
}

static long shut_down(socket_t *socket, long what) {
    if (what < 1 || what > (SHUT_INPUT | SHUT_OUTPUT)) return ERR_ARGUMENT;
    if (socket->state != SOCKET_IS_CONNECTED) return ERR_NOT_CONNECTED;
    net_changed = 1;
    if (what & SHUT_INPUT) {
        socket->ignore_input = 1;
        if (socket->kind == SOCKET_TCP) {
            if (socket->tcp && socket->count) tcp_recved(socket->tcp, socket->count);
            socket->count = 0;
        }
    }
    if ((what & SHUT_OUTPUT) && !socket->sent_end && socket->tcp) {
        int error = to_error(tcp_shutdown(socket->tcp, 0, 1));
        if (error) return error;
        socket->sent_end = 1;
        if (socket->received_end) let_go(socket);
    }
    return 0;
}

static long option_locked(socket_t *socket, unsigned long option, long value) {
    if (option == SOCKET_SHUT_DOWN) return shut_down(socket, value);
    if (option == SOCKET_TAKE_ERROR) return take_error(socket);
    if (option >= SOCKET_OPTIONS) return ERR_ARGUMENT;
    if (value < 0) return socket->options[option];
    if (value > 0x7FFFFFFF / 1000) return ERR_ARGUMENT;
    if (option == SOCKET_TTL && (value < 1 || value > 255)) return ERR_ARGUMENT;
    socket->options[option] = value;

    struct ip_pcb *ip = socket->tcp ? (struct ip_pcb *)socket->tcp :
                        socket->udp ? (struct ip_pcb *)socket->udp : (struct ip_pcb *)socket->icmp;
    if (!ip) return 0;          // Too late to matter
    int flag = option == SOCKET_REUSE ? SOF_REUSEADDR : option == SOCKET_KEEP_ALIVE ? SOF_KEEPALIVE : 0;
    if (flag && value) ip_set_option(ip, flag);
    if (flag && !value) ip_reset_option(ip, flag);
    if (option == SOCKET_TTL) ip->ttl = value;
    if (!socket->tcp || socket->state == SOCKET_IS_LISTENING) return 0;
    switch (option) {
        case SOCKET_NO_DELAY:
            if (value) tcp_nagle_disable(socket->tcp);
            else       tcp_nagle_enable(socket->tcp);
            tcp_output(socket->tcp);
            break;
        case SOCKET_KEEP_IDLE:  socket->tcp->keep_idle = value * 1000; break;
        case SOCKET_KEEP_EVERY: socket->tcp->keep_intvl = value * 1000; break;
        case SOCKET_KEEP_COUNT: socket->tcp->keep_cnt = value; break;
    }
    return 0;
}

long socket_option(socket_t *socket, unsigned long option, long value) {
    net_lock();
    long result = option_locked(socket, option, value);
    net_unlock();
    return result;
}

static int ready_locked(const socket_t *socket) {
    if (socket->kind != SOCKET_TCP)
        return (socket->count || socket->ignore_input ? READY_READ : 0) | (net_full ? 0 : READY_WRITE);
    switch (socket->state) {
        case SOCKET_IS_NEW:        return READY_WRITE | READY_HANGUP;
        case SOCKET_IS_CONNECTING: return 0;
        case SOCKET_IS_LISTENING:  return socket->accepted ? READY_READ : 0;
    }
    int ready = socket->error ? READY_ERROR : 0;
    if (!socket->tcp) return ready | READY_READ | READY_WRITE | READY_HANGUP;
    if (socket->count || socket->received_end || socket->ignore_input) ready |= READY_READ;
    if (socket->sent_end || (tcp_sndbuf(socket->tcp) >= TCP_MSS &&
                             tcp_sndqueuelen(socket->tcp) < TCP_SND_QUEUELEN - 8))
        ready |= READY_WRITE;
    return ready;
}

int socket_ready(socket_t *socket) {
    net_lock();
    int ready = ready_locked(socket);
    net_unlock();
    return ready;
}
