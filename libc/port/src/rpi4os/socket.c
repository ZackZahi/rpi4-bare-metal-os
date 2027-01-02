// socket.c - Does what Linux's system calls for sockets do, with those of this OS
//
// The kernel's calls never wait. So whatever has to wait here tries again each time something has
// changed, and looks in between if the user has pressed Ctrl+C.
//
// There is only IPv4: TCP, UDP, and ICMP for ping. A pair of connected sockets (socketpair()) is an
// ordinary connection from this system to itself.

#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include "syscall.h"
#include "private.h"

#define BUFFER_SIZE	64240		// What the kernel keeps for each direction of TCP
#define MAX_MESSAGE	65536
#define LOCALHOST	(0x7F000001UL << 16)

// What the kernel has no place for
static struct {
	long timeout[2];		// SO_RCVTIMEO and SO_SNDTIMEO in microseconds, 0 = none
	unsigned char kind;		// SOCKET_... + 1
	unsigned char broadcast;
} extra[__RPI4OS_FDS];

static long to_errno(long result)
{
	// For a socket, the words for these are others
	if (result == ERR_TOO_BIG) return -EMSGSIZE;
	return __rpi4os_result(result);
}

// dup()
void __rpi4os_socket_copied(int from, int to) { extra[to] = extra[from]; }

// ---- Addresses ----

static long read_address(const struct sockaddr *addr, socklen_t size, unsigned long *address)
{
	const struct sockaddr_in *in = (void *)addr;
	if (!addr) return -EFAULT;
	if (size < sizeof in->sin_family) return -EINVAL;
	if (in->sin_family != AF_INET) return -EAFNOSUPPORT;
	if (size < sizeof *in) return -EINVAL;
	*address = (unsigned long)ntohl(in->sin_addr.s_addr) << 16 | ntohs(in->sin_port);
	return 0;
}

static void write_address(struct sockaddr *addr, socklen_t *size, unsigned long address)
{
	struct sockaddr_in in = { .sin_family = AF_INET, .sin_port = htons(address & 0xFFFF),
		.sin_addr.s_addr = htonl(address >> 16) };
	if (!addr || !size) return;
	memcpy(addr, &in, *size < sizeof in ? *size : sizeof in);
	*size = sizeof in;
}

// ---- Waiting ----

typedef struct {
	long seen;
	long until;		// Uptime when the time is over, or 0
	int nonblock;
} wait_t;

static wait_t start_waiting(int fd, int writing, int nonblock)
{
	wait_t w = { .nonblock = nonblock || __rpi4os_nonblock(fd) };
	if (!w.nonblock && extra[fd].timeout[writing])
		w.until = os(SYS_CLOCK, CLOCK_UPTIME, 0, 0) + extra[fd].timeout[writing];
	w.seen = os(SYS_CHANGE, -1, 0, 0);
	return w;
}

// Something gave ERR_WAIT. Returns 0 when it is time to try again, or an error.
static long wait_more(wait_t *w)
{
	long ms = 100;		// Not longer, because not everything is announced
	if (w->nonblock) return -EAGAIN;
	if (__rpi4os_interrupted()) return -EINTR;
	if (w->until) {
		long left = (w->until - os(SYS_CLOCK, CLOCK_UPTIME, 0, 0) + 999) / 1000;
		if (left <= 0) return -EAGAIN;
		if (left < ms) ms = left;
	}
	w->seen = os(SYS_CHANGE, w->seen, ms, 0);
	return 0;
}

// ---- Opening and connecting ----

static long do_socket(int domain, int type, int protocol)
{
	int kind, base = type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (domain != AF_INET) return -EAFNOSUPPORT;
	if (base == SOCK_STREAM && (!protocol || protocol == IPPROTO_TCP)) kind = SOCKET_TCP;
	else if (base == SOCK_DGRAM && (!protocol || protocol == IPPROTO_UDP)) kind = SOCKET_UDP;
	else if (base == SOCK_DGRAM && protocol == IPPROTO_ICMP) kind = SOCKET_PING;
	else if (base == SOCK_RAW && protocol == IPPROTO_ICMP) kind = SOCKET_RAW_ICMP;
	else return -EPROTONOSUPPORT;
	long fd = __rpi4os_new_fd(os(SYS_SOCKET, kind, 0, 0), type & SOCK_NONBLOCK, type & SOCK_CLOEXEC);
	if (fd < 0) return fd;
	memset(&extra[fd], 0, sizeof extra[fd]);
	extra[fd].kind = kind + 1;
	return fd;
}

static long do_bind(int fd, const struct sockaddr *addr, socklen_t size)
{
	unsigned long address;
	long error = read_address(addr, size, &address);
	return error ? error : to_errno(os(SYS_BIND, fd, address, 0));
}

static long do_connect(int fd, const struct sockaddr *addr, socklen_t size)
{
	unsigned long address = 0;
	// AF_UNSPEC: a UDP socket forgets who it was connected to
	if (addr && size >= sizeof addr->sa_family && addr->sa_family == AF_UNSPEC)
		return to_errno(os(SYS_CONNECT, fd, 0, 0));
	long error = read_address(addr, size, &address);
	if (error) return error;
	socket_info_t info;
	long result = os(SYS_SOCKINFO, fd, &info, 0);
	if (result < 0) return to_errno(result);
	int busy = info.state == SOCKET_IS_CONNECTING;
	wait_t w = start_waiting(fd, 1, 0);
	result = os(SYS_CONNECT, fd, address, 0);
	if (result != ERR_WAIT) return to_errno(result);
	if (w.nonblock) return busy ? -EALREADY : -EINPROGRESS;
	while (1) {
		os(SYS_SOCKINFO, fd, &info, 0);
		if (info.state == SOCKET_IS_CONNECTED) return 0;
		if (info.state != SOCKET_IS_CONNECTING) {
			error = os(SYS_SOCKOPT, fd, SOCKET_TAKE_ERROR, 0);
			return error ? to_errno(error) : -ECONNABORTED;
		}
		error = wait_more(&w);
		if (error) return error == -EAGAIN ? -EINPROGRESS : error;
	}
}

static long do_accept(int fd, struct sockaddr *addr, socklen_t *size, int flags)
{
	if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) return -EINVAL;
	wait_t w = start_waiting(fd, 0, 0);
	long new, error;
	while ((new = os(SYS_ACCEPT, fd, 0, 0)) == ERR_WAIT)
		if ((error = wait_more(&w)) != 0) return error;
	new = __rpi4os_new_fd(new, flags & SOCK_NONBLOCK, flags & SOCK_CLOEXEC);
	if (new < 0) return new;
	memset(&extra[new], 0, sizeof extra[new]);
	extra[new].kind = SOCKET_TCP + 1;
	socket_info_t info;
	if (os(SYS_SOCKINFO, new, &info, 0) == 0) write_address(addr, size, info.remote);
	return new;
}

static long do_name(int fd, struct sockaddr *addr, socklen_t *size, int other)
{
	socket_info_t info;
	long result = os(SYS_SOCKINFO, fd, &info, 0);
	if (result < 0) return to_errno(result);
	if (other && info.state != SOCKET_IS_CONNECTED) return -ENOTCONN;
	write_address(addr, size, other ? info.remote : info.local);
	return 0;
}

// ---- Sending and receiving ----

static long do_send(int fd, const void *buf, size_t size, int flags, const struct sockaddr *addr, socklen_t addr_size)
{
	unsigned long address = 0;
	size_t done = 0;
	long result;
	if (flags & MSG_OOB) return -EOPNOTSUPP;
	// TCP ignores the address. Others need one if they aren't connected.
	if (addr && extra[fd].kind != SOCKET_TCP + 1 && (result = read_address(addr, addr_size, &address)))
		return result;
	if (__rpi4os_interrupted()) return -EINTR;
	wait_t w = start_waiting(fd, 1, flags & MSG_DONTWAIT);
	do {
		result = rpi4os_call(SYS_SEND, fd, (long)buf + done, size - done, address);
		if (result >= 0) {
			done += result;
		} else if (result == ERR_WAIT) {
			result = wait_more(&w);
			if (result) return done ? (long)done : result;
		} else {
			if (done) return done;	// The next call gives the error
			if (result == ERR_PIPE && !(flags & MSG_NOSIGNAL)) __rpi4os_send_signal(SIGPIPE);
			if (result == ERR_NOT_CONNECTED && extra[fd].kind != SOCKET_TCP + 1) return -EDESTADDRREQ;
			return to_errno(result);
		}
	} while (done < size || result == 0 && size);
	return done;
}

// info: from and size are filled in
static long receive(int fd, void *buf, size_t size, int flags, receive_info_t *info)
{
	size_t done = 0;
	if (flags & MSG_OOB) return -EINVAL;
	info->flags = flags & MSG_PEEK ? RECEIVE_PEEK : 0;
	wait_t w = start_waiting(fd, 0, flags & MSG_DONTWAIT);
	// MSG_WAITALL is only for a stream, and can't be combined with looking ahead
	int all = flags & MSG_WAITALL && !(flags & MSG_PEEK) && extra[fd].kind == SOCKET_TCP + 1;
	while (1) {
		long result = rpi4os_call(SYS_RECEIVE, fd, (long)buf + done, size - done, (long)info);
		if (result >= 0) {
			done += result;
			if (!all || result == 0 || done == size) return done;
			continue;
		}
		long error = result == ERR_WAIT ? wait_more(&w) : to_errno(result);
		if (error) return done ? (long)done : error;
	}
}

static long do_receive(int fd, void *buf, size_t size, int flags, struct sockaddr *addr, socklen_t *addr_size)
{
	receive_info_t info;
	long result = receive(fd, buf, size, flags, &info);
	if (result < 0) return result;
	// A TCP connection has only one sender, so it isn't told
	if (extra[fd].kind != SOCKET_TCP + 1) write_address(addr, addr_size, info.from);
	else if (addr_size) *addr_size = 0;
	return flags & MSG_TRUNC && extra[fd].kind != SOCKET_TCP + 1 ? (long)info.size : result;
}

long __rpi4os_socket_read(int fd, void *buf, unsigned long size)
{
	receive_info_t info;
	return size ? receive(fd, buf, size, 0, &info) : 0;
}

long __rpi4os_socket_write(int fd, const void *buf, unsigned long size)
{
	return do_send(fd, buf, size, 0, 0, 0);
}

static long total_size(const struct msghdr *m)
{
	size_t total = 0;
	if (m->msg_iovlen < 0 || m->msg_iovlen > IOV_MAX) return -EMSGSIZE;
	for (int i = 0; i < m->msg_iovlen; i++) {
		if (m->msg_iov[i].iov_len > SSIZE_MAX - total) return -EINVAL;
		total += m->msg_iov[i].iov_len;
	}
	return total;
}

// The pieces of a message have to go in one call, or they would be several messages. For TCP, a
// part of them is fine too.
static long send_pieces(int fd, const struct msghdr *m, int flags, size_t total)
{
	char together[MAX_MESSAGE];
	size_t used = 0;
	if (total > sizeof together && extra[fd].kind != SOCKET_TCP + 1) return -EMSGSIZE;
	for (int i = 0; i < m->msg_iovlen && used < sizeof together; i++) {
		size_t n = m->msg_iov[i].iov_len;
		if (n > sizeof together - used) n = sizeof together - used;
		memcpy(together + used, m->msg_iov[i].iov_base, n);
		used += n;
	}
	return do_send(fd, together, used, flags, m->msg_name, m->msg_namelen);
}

static long do_sendmsg(int fd, const struct msghdr *m, int flags)
{
	long total = total_size(m);
	if (total < 0) return total;
	// There is nothing that can go along with a message, such as open files
	if (flags & MSG_FASTOPEN || m->msg_controllen) return -EOPNOTSUPP;
	if (m->msg_iovlen == 1)
		return do_send(fd, m->msg_iov->iov_base, total, flags, m->msg_name, m->msg_namelen);
	return send_pieces(fd, m, flags, total);
}

static long receive_pieces(int fd, const struct msghdr *m, int flags, size_t total, receive_info_t *info)
{
	char together[MAX_MESSAGE];
	long n = receive(fd, together, total < sizeof together ? total : sizeof together, flags, info);
	for (long i = 0, done = 0; done < n; i++) {
		size_t part = m->msg_iov[i].iov_len;
		if (part > n - done) part = n - done;
		memcpy(m->msg_iov[i].iov_base, together + done, part);
		done += part;
	}
	return n;
}

static long do_recvmsg(int fd, struct msghdr *m, int flags)
{
	receive_info_t info;
	long total = total_size(m);
	if (total < 0) return total;
	long result = m->msg_iovlen == 1 ? receive(fd, m->msg_iov->iov_base, total, flags, &info)
	                                 : receive_pieces(fd, m, flags, total, &info);
	if (result < 0) return result;
	int message = extra[fd].kind != SOCKET_TCP + 1;
	if (message) write_address(m->msg_name, &m->msg_namelen, info.from);
	else m->msg_namelen = 0;
	m->msg_controllen = 0;
	m->msg_flags = message && info.size > (size_t)result ? MSG_TRUNC : 0;
	return message && flags & MSG_TRUNC ? (long)info.size : result;
}

// ---- Settings ----

static int kernel_option(int level, int name)
{
	if (level == SOL_SOCKET) {
		if (name == SO_REUSEADDR) return SOCKET_REUSE;
		if (name == SO_KEEPALIVE) return SOCKET_KEEP_ALIVE;
	} else if (level == IPPROTO_TCP) {
		if (name == TCP_NODELAY) return SOCKET_NO_DELAY;
		if (name == TCP_KEEPIDLE) return SOCKET_KEEP_IDLE;
		if (name == TCP_KEEPINTVL) return SOCKET_KEEP_EVERY;
		if (name == TCP_KEEPCNT) return SOCKET_KEEP_COUNT;
	} else if (level == IPPROTO_IP && name == IP_TTL) {
		return SOCKET_TTL;
	}
	return -1;
}

static int is_on_off(int option)
{
	return option == SOCKET_REUSE || option == SOCKET_KEEP_ALIVE || option == SOCKET_NO_DELAY;
}

static long set_option(int fd, int level, int name, const void *value, socklen_t size)
{
	if (level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO)) {
		const struct timeval *tv = value;
		if (size < sizeof *tv) return -EINVAL;
		if (tv->tv_usec < 0 || tv->tv_usec >= 1000000) return -EDOM;
		extra[fd].timeout[name == SO_SNDTIMEO] = tv->tv_sec < 0 || tv->tv_sec > 1L << 40 ? 0 :
			tv->tv_sec * 1000000 + tv->tv_usec;
		return 0;
	}
	if (level == SOL_SOCKET && name == SO_LINGER) {
		// Waiting until all is sent isn't there, only breaking it off
		const struct linger *l = value;
		if (size < sizeof *l) return -EINVAL;
		return to_errno(os(SYS_SOCKOPT, fd, SOCKET_ABORT, l->l_onoff && !l->l_linger));
	}
	int number, option = kernel_option(level, name);
	if (size < sizeof number) {
		if (level != IPPROTO_IP || size < 1) return -EINVAL;
		number = *(const unsigned char *)value;
	} else {
		memcpy(&number, value, sizeof number);
	}
	if (option >= 0) {
		if (is_on_off(option)) number = number != 0;
		if (option == SOCKET_TTL && number == -1) number = 64;
		return number < 0 ? -EINVAL : to_errno(os(SYS_SOCKOPT, fd, option, number));
	}
	if (level == SOL_SOCKET) switch (name) {
	case SO_BROADCAST: extra[fd].broadcast = number != 0; return 0;	// It always may
	case SO_RCVBUF:			// The sizes are fixed. Others are free to choose, too.
	case SO_SNDBUF:
	case SO_RCVLOWAT:
	case SO_PRIORITY:
	case SO_OOBINLINE:
	case SO_DONTROUTE: return 0;
	}
	if (level == IPPROTO_IP && name == IP_TOS) return 0;
	return -ENOPROTOOPT;
}

static long get_option(int fd, int level, int name, void *value, socklen_t *size)
{
	union { int number; struct timeval tv; struct linger linger; } v = { 0 };
	socklen_t length = sizeof v.number;
	socket_info_t info;
	int option = kernel_option(level, name);
	os(SYS_SOCKINFO, fd, &info, 0);
	if (option >= 0) {
		static const int normal[] = { [SOCKET_KEEP_IDLE] = 7200, [SOCKET_KEEP_EVERY] = 75,
			[SOCKET_KEEP_COUNT] = 9, [SOCKET_TTL] = 255 };
		v.number = os(SYS_SOCKOPT, fd, option, -1);
		if (!v.number && option < sizeof normal / sizeof *normal) v.number = normal[option];
	} else if (level == SOL_SOCKET) switch (name) {
	case SO_ERROR: {
		long error = os(SYS_SOCKOPT, fd, SOCKET_TAKE_ERROR, 0);
		v.number = error ? -to_errno(error) : 0;
		break;
	}
	case SO_TYPE: v.number = info.kind == SOCKET_TCP ? SOCK_STREAM :
			info.kind == SOCKET_RAW_ICMP ? SOCK_RAW : SOCK_DGRAM; break;
	case SO_PROTOCOL: v.number = info.kind == SOCKET_TCP ? IPPROTO_TCP :
			info.kind == SOCKET_UDP ? IPPROTO_UDP : IPPROTO_ICMP; break;
	case SO_DOMAIN: v.number = AF_INET; break;
	case SO_ACCEPTCONN: v.number = info.state == SOCKET_IS_LISTENING; break;
	case SO_BROADCAST: v.number = extra[fd].broadcast; break;
	case SO_RCVBUF:
	case SO_SNDBUF: v.number = BUFFER_SIZE; break;
	case SO_RCVLOWAT: v.number = 1; break;
	case SO_PRIORITY:
	case SO_OOBINLINE:
	case SO_DONTROUTE: break;
	case SO_RCVTIMEO:
	case SO_SNDTIMEO: {
		long us = extra[fd].timeout[name == SO_SNDTIMEO];
		v.tv = (struct timeval){ us / 1000000, us % 1000000 };
		length = sizeof v.tv;
		break;
	}
	case SO_LINGER:
		v.linger.l_onoff = os(SYS_SOCKOPT, fd, SOCKET_ABORT, -1);
		length = sizeof v.linger;
		break;
	default: return -ENOPROTOOPT;
	} else if (level == IPPROTO_TCP && name == TCP_MAXSEG) {
		v.number = 1460;
	} else if (level != IPPROTO_IP || name != IP_TOS) {
		return -ENOPROTOOPT;
	}
	if (*size > length) *size = length;
	memcpy(value, &v, *size);
	return 0;
}

// ---- Two sockets that are connected to each other ----

static long do_pair(int domain, int type, int protocol, int *fds)
{
	int base = type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (domain != AF_UNIX) return -EOPNOTSUPP;
	if (base == SOCK_SEQPACKET || protocol && protocol != PF_UNIX) return -EPROTONOSUPPORT;
	long a = do_socket(AF_INET, base, 0);
	if (a < 0) return a;
	long b = do_socket(AF_INET, base, 0);
	long error = b < 0 ? b : 0, listener = a;
	socket_info_t info, other;
	// Any port. Nobody else can come in between: we look who it is.
	if (!error) error = to_errno(os(SYS_BIND, a, LOCALHOST, 0));
	if (!error && base == SOCK_STREAM) error = to_errno(os(SYS_LISTEN, a, 1, 0));
	if (!error) error = to_errno(os(SYS_SOCKINFO, a, &info, 0));
	if (base == SOCK_DGRAM) {
		if (!error) error = to_errno(os(SYS_BIND, b, LOCALHOST, 0));
		if (!error) error = to_errno(os(SYS_SOCKINFO, b, &other, 0));
		if (!error) error = to_errno(os(SYS_CONNECT, a, other.local, 0));
		if (!error) error = to_errno(os(SYS_CONNECT, b, info.local, 0));
	} else if (!error) {
		wait_t w = { .seen = -1 };
		long result = os(SYS_CONNECT, b, info.local, 0);
		if (result != ERR_WAIT && result < 0) error = to_errno(result);
		a = -1;
		while (!error) {
			os(SYS_SOCKINFO, b, &info, 0);
			long got = os(SYS_ACCEPT, listener, 0, 0);
			if (got >= 0) {
				os(SYS_SOCKINFO, got, &other, 0);
				if (other.remote == info.local) {
					a = __rpi4os_new_fd(got, 0, 0);
					memset(&extra[a], 0, sizeof extra[a]);
					extra[a].kind = SOCKET_TCP + 1;
					break;
				}
				os(SYS_CLOSE, got, 0, 0);
			} else if (got != ERR_WAIT) {
				error = to_errno(got);
			} else if (info.state == SOCKET_IS_ENDED) {
				error = -ECONNABORTED;
			} else {
				w.seen = os(SYS_CHANGE, w.seen, 100, 0);
			}
		}
		__rpi4os_syscall(SYS_close, listener, 0, 0, 0, 0, 0);
		if (!error) {
			// A pair has no reason to hold back small pieces
			os(SYS_SOCKOPT, a, SOCKET_NO_DELAY, 1);
			os(SYS_SOCKOPT, b, SOCKET_NO_DELAY, 1);
		}
	}
	if (error) {
		if (a >= 0) __rpi4os_syscall(SYS_close, a, 0, 0, 0, 0, 0);
		if (b >= 0) __rpi4os_syscall(SYS_close, b, 0, 0, 0, 0, 0);
		return error;
	}
	__rpi4os_set_flags(a, type & SOCK_NONBLOCK, type & SOCK_CLOEXEC);
	__rpi4os_set_flags(b, type & SOCK_NONBLOCK, type & SOCK_CLOEXEC);
	fds[0] = a;
	fds[1] = b;
	return 0;
}

// ---- All of them ----

long __rpi4os_socket_call(long n, long a, long b, long c, long d, long e, long f)
{
	if (n == SYS_socket) return do_socket(a, b, c);
	if (n == SYS_socketpair) return do_pair(a, b, c, (void *)d);

	if ((n < SYS_bind || n > SYS_recvmsg) && n != SYS_accept4) return -ENOSYS;

	// These are for an open one
	if (a < 0 || a >= __RPI4OS_FDS) return -EBADF;
	long kind = __rpi4os_kind(a);
	if (kind < 0) return kind;
	if (kind != KIND_SOCKET) return -ENOTSOCK;
	if (!extra[a].kind) {		// We got it from the program that started us, as 0, 1 or 2
		socket_info_t info;
		os(SYS_SOCKINFO, a, &info, 0);
		extra[a].kind = info.kind + 1;
	}
	switch (n) {
	case SYS_bind:        return do_bind(a, (void *)b, c);
	case SYS_listen:      return to_errno(os(SYS_LISTEN, a, b < 0 ? 128 : b, 0));
	case SYS_connect:     return do_connect(a, (void *)b, c);
	case SYS_accept:      return do_accept(a, (void *)b, (void *)c, 0);
	case SYS_accept4:     return do_accept(a, (void *)b, (void *)c, d);
	case SYS_getsockname: return do_name(a, (void *)b, (void *)c, 0);
	case SYS_getpeername: return do_name(a, (void *)b, (void *)c, 1);
	case SYS_sendto:      return do_send(a, (void *)b, c, d, (void *)e, f);
	case SYS_recvfrom:    return do_receive(a, (void *)b, c, d, (void *)e, (void *)f);
	case SYS_sendmsg:     return do_sendmsg(a, (void *)b, c);
	case SYS_recvmsg:     return do_recvmsg(a, (void *)b, c);
	case SYS_setsockopt:  return set_option(a, b, c, (void *)d, e);
	case SYS_getsockopt:  return get_option(a, b, c, (void *)d, (void *)e);
	case SYS_shutdown:
		if (b < SHUT_RD || b > SHUT_RDWR) return -EINVAL;
		return to_errno(os(SYS_SOCKOPT, a, SOCKET_SHUT_DOWN, b + 1));	// 1, 2 or 3
	}
	return -ENOSYS;
}
