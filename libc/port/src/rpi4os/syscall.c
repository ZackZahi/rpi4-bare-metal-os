// syscall.c - Does what Linux's system calls do, with those of this OS
//
// musl is made for Linux: it calls the kernel with Linux's numbers, structs and errors. All of
// that ends up in __rpi4os_syscall(), at the end of this file. So the kernel doesn't have to
// know anything about Linux.
//
// The kernel has less than Linux, so some things are kept here, in the program itself:
//   - Flags of open files, such as O_NONBLOCK
//   - The settings of the terminal (tcsetattr), and editing a line if those aren't the usual
//     ones: see terminal.c
//   - Signals, which a program can only get from itself and from Ctrl+C: see signal.c
//   - Waiting for the network: see socket.c
//
// What isn't there at all gives -ENOSYS: threads, fork().

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysinfo.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include "syscall.h"
#include "kstat.h"
#include "libc.h"
#include "futex.h"
#include "private.h"

#define FDS __RPI4OS_FDS

static struct {
	unsigned char keep;		// FD_CLOEXEC was turned off. That changes nothing, because
					// a program only ever gets 0, 1 and 2 from another one.
	unsigned char nonblock;
	unsigned char closed;		// Only for 0 to 2: see do_close()
} flags[FDS];

long __rpi4os_result(long result)
{
	static const unsigned char errors[] = {
		[-ERR_ARGUMENT] = EINVAL,       [-ERR_ADDRESS] = EFAULT,
		[-ERR_NOT_FOUND] = ENOENT,      [-ERR_EXISTS] = EEXIST,
		[-ERR_NOT_FOLDER] = ENOTDIR,    [-ERR_IS_FOLDER] = EISDIR,
		[-ERR_NOT_EMPTY] = ENOTEMPTY,   [-ERR_NAME] = ENAMETOOLONG,
		[-ERR_READ_ONLY] = EACCES,      [-ERR_IN_USE] = EBUSY,
		[-ERR_NOT_OPEN] = EBADF,        [-ERR_TOO_MANY_FILES] = EMFILE,
		[-ERR_NO_MEMORY] = ENOMEM,      [-ERR_DISK_FULL] = ENOSPC,
		[-ERR_TOO_BIG] = EFBIG,         [-ERR_CARD] = EIO,
		[-ERR_PIPE] = EPIPE,            [-ERR_KEYBOARD] = EIO,
		[-ERR_NOT_PROGRAM] = ENOEXEC,   [-ERR_TOO_MANY_TASKS] = EAGAIN,
		[-ERR_NO_TASK] = ESRCH,         [-ERR_NOT_ALLOWED] = EPERM,
		[-ERR_SCREEN] = ENODEV,         [-ERR_NO_POSITION] = ESPIPE,
		[-ERR_OTHER_DISK] = EXDEV,      [-ERR_NO_NETWORK] = EAFNOSUPPORT,
		[-ERR_WAIT] = EAGAIN,           [-ERR_REFUSED] = ECONNREFUSED,
		[-ERR_RESET] = ECONNRESET,      [-ERR_NO_ANSWER] = ETIMEDOUT,
		[-ERR_NO_ROUTE] = ENETUNREACH,  [-ERR_ADDRESS_USED] = EADDRINUSE,
		[-ERR_NO_ADDRESS] = EADDRNOTAVAIL, [-ERR_NOT_CONNECTED] = ENOTCONN,
		[-ERR_CONNECTED] = EISCONN,     [-ERR_NOT_SOCKET] = ENOTSOCK,
	};
	if (result >= 0) return result;
	return -result < (long)sizeof errors ? -errors[-result] : -EIO;
}

static long ok(long result) { return __rpi4os_result(result); }

// ---- File numbers ----

static int is_open(int fd)
{
	return fd >= 0 && fd < FDS && !flags[fd].closed && os(SYS_KIND, fd, 0, 0) >= 0;
}

static void new_fd(int fd)
{
	flags[fd].keep = flags[fd].nonblock = flags[fd].closed = 0;
}

// The lowest free number is for the next file. The kernel never gives one below 3, but
// programs that close 0, 1 or 2 count on it.
static long give(long fd)
{
	if (fd < 0) return ok(fd);
	for (int i = 0; i < 3; i++) {
		if (!flags[i].closed) continue;
		long result = os(SYS_COPYFD, fd, i, 1);
		os(SYS_CLOSE, fd, 0, 0);
		if (result < 0) return ok(result);
		fd = i;
		break;
	}
	new_fd(fd);
	return fd;
}

// What socket.c needs to know about file numbers
int __rpi4os_nonblock(int fd) { return flags[fd].nonblock; }

long __rpi4os_kind(int fd) { return is_open(fd) ? os(SYS_KIND, fd, 0, 0) : -EBADF; }

void __rpi4os_set_flags(int fd, int nonblock, int close_on_exec)
{
	flags[fd].nonblock = nonblock != 0;
	flags[fd].keep = !close_on_exec;
}

long __rpi4os_new_fd(long fd, int nonblock, int close_on_exec)
{
	fd = give(fd);
	if (fd >= 0) __rpi4os_set_flags(fd, nonblock, close_on_exec);
	return fd;
}

static long do_close(int fd)
{
	if (!is_open(fd)) return -EBADF;
	if (fd > 2) return ok(os(SYS_CLOSE, fd, 0, 0));
	// For the kernel, these are always open. Put /dev/null there, so that what was there
	// really gets closed: it could be a pipe.
	if (os(SYS_KIND, fd, 0, 0) != KIND_SERIAL) {
		long null = os(SYS_OPEN, PATH_NULL, OPEN_READ | OPEN_WRITE, 0);
		if (null < 0) return ok(null);
		os(SYS_COPYFD, null, fd, 1);
		os(SYS_CLOSE, null, 0, 0);
	}
	flags[fd].closed = 1;
	return 0;
}

static long copy_fd(int fd, int to, int exact, int keep)
{
	if (!is_open(fd)) return -EBADF;
	if (to < 0 || to >= FDS) return exact ? -EBADF : -EINVAL;
	int nonblock = flags[fd].nonblock;
	long result = os(SYS_COPYFD, fd, to, exact);
	if (result < 0) return ok(result);
	if (!exact && to < 3) result = give(result);
	if (result < 0) return result;
	new_fd(result);
	flags[result].nonblock = nonblock;
	flags[result].keep = keep;
	__rpi4os_socket_copied(fd, result);
	return result;
}

static long status_flags(int fd)
{
	file_info_t info;
	if (!is_open(fd)) return -EBADF;
	long result = os(SYS_FDINFO, fd, &info, 0);
	if (result < 0) return ok(result);
	// As on Unix, where 0, 1 and 2 are all the same open terminal: "ls | vim -" reads from 2
	if (info.kind == KIND_SERIAL) info.flags |= OPEN_READ | OPEN_WRITE;
	int f = !(info.flags & OPEN_WRITE) ? O_RDONLY : info.flags & OPEN_READ ? O_RDWR : O_WRONLY;
	if (info.flags & OPEN_APPEND) f |= O_APPEND;
	if (flags[fd].nonblock) f |= O_NONBLOCK;
	return f;
}

static long do_fcntl(int fd, int command, long value)
{
	if (!is_open(fd)) return -EBADF;
	switch (command) {
	case F_DUPFD:
	case F_DUPFD_CLOEXEC: return copy_fd(fd, value, 0, command == F_DUPFD);
	case F_GETFD: return flags[fd].keep ? 0 : FD_CLOEXEC;
	case F_SETFD: flags[fd].keep = !(value & FD_CLOEXEC); return 0;
	case F_GETFL: return status_flags(fd);
	case F_SETFL:
		// The kernel can't turn O_APPEND on or off for an open file
		if ((value ^ status_flags(fd)) & O_APPEND) return -EINVAL;
		flags[fd].nonblock = !!(value & O_NONBLOCK);
		return 0;
	// Locks only work between programs that all ask for them. None here does.
	case F_SETLK:
	case F_SETLKW: return 0;
	case F_GETLK: ((struct flock *)value)->l_type = F_UNLCK; return 0;
	}
	return -EINVAL;
}

static long do_ioctl(int fd, int request, void *argument)
{
	if (!is_open(fd)) return -EBADF;
	switch (request) {
	case FIONBIO: flags[fd].nonblock = *(int *)argument != 0; return 0;
	case FIOCLEX:
	case FIONCLEX: flags[fd].keep = request == FIONCLEX; return 0;
	}
	socket_info_t info;
	if (request == FIONREAD && os(SYS_SOCKINFO, fd, &info, 0) == 0) {
		*(int *)argument = info.readable;
		return 0;
	}
	return __rpi4os_ioctl(fd, request, argument);	// The rest is for terminals
}

// ---- Paths ----

// What a path means if relative ones start at an open folder. buf: PATH_MAX characters. Without
// a '/' at the end, which the kernel doesn't always understand.
static long full_path(int folder, const char *path, char *buf)
{
	size_t n = 0, length = strlen(path);
	if (!length) return -ENOENT;
	if (folder != AT_FDCWD && path[0] != '/') {
		if (!is_open(folder)) return -EBADF;
		long got = folder ? os(SYS_GETDIR, buf, PATH_MAX, folder) : ERR_NOT_FOLDER;
		if (got < 0) return ok(got);
		n = got;
		if (buf[n - 1] != '/') buf[n++] = '/';
	}
	while (length > 1 && path[length - 1] == '/') length--;
	if (n + length >= PATH_MAX) return -ENAMETOOLONG;
	memcpy(buf + n, path, length);
	buf[n + length] = 0;
	return 0;
}

#define WITH_PATH(name, folder, path) \
	char name[PATH_MAX]; \
	do { \
		long error = full_path(folder, path, name); \
		if (error) return error; \
	} while (0)

static long do_open(int folder, const char *user_path, int f)
{
	WITH_PATH(path, folder, user_path);
	int mode = f & O_ACCMODE;
	// "name/" can only be a folder, and this makes files
	if (f & O_CREAT && *user_path && user_path[strlen(user_path) - 1] == '/') return -EISDIR;
	if ((f & O_PATH) == O_PATH) mode = O_RDONLY;
	int want = mode == O_RDONLY ? OPEN_READ : mode == O_WRONLY ? OPEN_WRITE : OPEN_READ | OPEN_WRITE;
	if (f & O_DIRECTORY) {
		if (mode != O_RDONLY) return -EISDIR;
		return give(os(SYS_OPEN, path, OPEN_READ | OPEN_FOLDER, 0));
	}
	if (f & O_CREAT) {
		int create = OPEN_WRITE | OPEN_CREATE | (f & O_EXCL ? OPEN_NEW : 0);
		if (mode != O_RDONLY) {
			want |= create;
		} else {
			// The kernel only creates a file for someone who writes to it
			long fd = os(SYS_OPEN, path, create, 0);
			if (fd < 0 && (f & O_EXCL || fd != ERR_READ_ONLY)) return ok(fd);
			if (fd >= 0) os(SYS_CLOSE, fd, 0, 0);
		}
	}
	if (f & O_APPEND && mode != O_RDONLY) want |= OPEN_APPEND;
	long fd = os(SYS_OPEN, path, want, 0);
	if (fd == ERR_IS_FOLDER && mode == O_RDONLY)
		fd = os(SYS_OPEN, path, OPEN_READ | OPEN_FOLDER, 0);
	if (fd < 0) return ok(fd);
	// Not with OPEN_TRUNCATE. That fails if we have the same file open to read it.
	if (f & O_TRUNC && mode != O_RDONLY && os(SYS_KIND, fd, 0, 0) == KIND_FILE) {
		long error = os(SYS_RESIZE, fd, 0, 0);
		if (error < 0) {
			os(SYS_CLOSE, fd, 0, 0);
			return ok(error);
		}
	}
	fd = give(fd);
	if (fd >= 0) flags[fd].nonblock = !!(f & O_NONBLOCK);
	return fd;
}

static long fill_stat(long result, const file_info_t *info, struct kstat *st)
{
	static const unsigned modes[] = {
		[KIND_SERIAL] = S_IFCHR | 0620, [KIND_FILE] = S_IFREG | 0755, [KIND_PIPE] = S_IFIFO | 0600,
		[KIND_FOLDER] = S_IFDIR | 0755, [KIND_NULL] = S_IFCHR | 0666,
		[KIND_SOCKET] = S_IFSOCK | 0777,
	};
	if (result < 0) return ok(result);
	memset(st, 0, sizeof *st);
	st->st_dev = info->disk + 1;
	st->st_ino = info->id;
	st->st_mode = modes[info->kind] & ~(info->read_only ? 0222 : 0);
	st->st_nlink = 1;
	st->st_rdev = S_ISCHR(st->st_mode) ? info->kind + 1 : 0;
	st->st_size = info->size;
	st->st_blksize = 4096;
	st->st_blocks = (info->size + 511) / 512;
	st->st_mtime_sec = info->changed / 1000000;
	st->st_mtime_nsec = info->changed % 1000000 * 1000;
	st->st_atime_sec = st->st_ctime_sec = st->st_mtime_sec;
	st->st_atime_nsec = st->st_ctime_nsec = st->st_mtime_nsec;
	return 0;
}

static long stat_fd(int fd, struct kstat *st)
{
	file_info_t info;
	if (!is_open(fd)) return -EBADF;
	return fill_stat(os(SYS_FDINFO, fd, &info, 0), &info, st);
}

static long stat_path(int folder, const char *user_path, struct kstat *st, int f)
{
	if (f & AT_EMPTY_PATH && !*user_path) return stat_fd(folder, st);
	WITH_PATH(path, folder, user_path);
	file_info_t info;
	long result = fill_stat(os(SYS_PATHINFO, path, &info, 0), &info, st);
	if (!result && user_path[strlen(user_path) - 1] == '/' && !S_ISDIR(st->st_mode)) return -ENOTDIR;
	return result;
}

static long do_access(int folder, const char *path, int mode)
{
	struct kstat st;
	long result = stat_path(folder, path, &st, 0);
	return result ? result : mode & W_OK && !(st.st_mode & 0200) ? -EACCES : 0;
}

static long do_unlink(int folder, const char *user_path, int f)
{
	WITH_PATH(path, folder, user_path);
	struct kstat st;
	long result = stat_path(AT_FDCWD, path, &st, 0);
	if (result) return result;
	if (f & AT_REMOVEDIR && !S_ISDIR(st.st_mode)) return -ENOTDIR;
	if (!(f & AT_REMOVEDIR) && S_ISDIR(st.st_mode)) return -EISDIR;
	return ok(os(SYS_REMOVE, path, 0, 0));
}

static long do_rename(int old_folder, const char *old, int new_folder, const char *new, int f)
{
	WITH_PATH(old_path, old_folder, old);
	WITH_PATH(new_path, new_folder, new);
	if (f) return -EINVAL;
	long result = os(SYS_RENAME, old_path, new_path, 0);
	return result == ERR_NOT_ALLOWED ? -EINVAL : ok(result);
}

static long do_utimens(int folder, const char *user_path, const struct timespec *times)
{
	char path[PATH_MAX];
	long result;
	if (user_path) {
		result = full_path(folder, user_path, path);
	} else {
		// futimens(). The kernel only does this for a path, and a file has none.
		result = is_open(folder) ? -ENOSYS : -EBADF;
	}
	if (result) return result;
	long us = os(SYS_CLOCK, CLOCK_DATE, 0, 0);
	if (times && times[1].tv_nsec == UTIME_OMIT) return do_access(AT_FDCWD, path, F_OK);
	if (times && times[1].tv_nsec != UTIME_NOW)
		us = times[1].tv_sec * 1000000 + times[1].tv_nsec / 1000;
	return ok(os(SYS_SETTIME, path, us < 0 ? 0 : us, 0));
}

static long do_truncate(const char *user_path, long size)
{
	long fd = do_open(AT_FDCWD, user_path, O_WRONLY);
	if (fd < 0) return fd;
	long result = ok(os(SYS_RESIZE, fd, size, 0));
	do_close(fd);
	return result;
}

static long do_resize(int fd, long size)
{
	if (size < 0) return -EINVAL;
	if (!is_open(fd)) return -EBADF;
	return ok(os(SYS_RESIZE, fd, size, 0));
}

// posix_fallocate()
static long do_allocate(int fd, long mode, long offset, long size)
{
	struct kstat st;
	if (mode) return -EOPNOTSUPP;
	long result = stat_fd(fd, &st);
	if (result) return result;
	return offset + size > st.st_size ? do_resize(fd, offset + size) : 0;
}

static long do_getdents(int fd, char *buf, size_t size)
{
	size_t used = 0;
	if (!is_open(fd)) return -EBADF;
	while (size - used >= sizeof(struct dirent)) {
		dir_entry_t entry;
		long result = os(SYS_READDIR, fd, &entry, 1);
		if (result < 0) return used ? (long)used : ok(result);
		if (result == 0) break;
		struct dirent *d = (void *)(buf + used);
		size_t length = strlen(entry.name);
		d->d_ino = entry.id;
		d->d_off = os(SYS_SEEK, fd, 0, SEEK_FROM_HERE);
		d->d_type = entry.is_dir ? DT_DIR : DT_REG;
		d->d_reclen = offsetof(struct dirent, d_name) + length + 1 + 7 & -8;
		memcpy(d->d_name, entry.name, length + 1);
		used += d->d_reclen;
	}
	return used;
}

static long do_statfs(struct statfs *s, int disk)
{
	memset(s, 0, sizeof *s);
	s->f_bsize = s->f_frsize = 4096;
	s->f_namelen = DIR_NAME_MAX - 1;
	if (disk == 1) {
		disk_info_t info;
		long result = os(SYS_DISK, &info, 0, 0);
		if (result < 0) return ok(result);
		s->f_type = 0x4d44;	// FAT
		s->f_blocks = info.size / 4096;
		s->f_bfree = s->f_bavail = info.free / 4096;
	} else {
		system_info_t info;
		os(SYS_INFO, &info, 0, 0);
		s->f_type = 0x01021994;	// Files in RAM
		s->f_blocks = info.pages;
		s->f_bfree = s->f_bavail = info.pages_free;
	}
	return 0;
}

// ---- Reading and writing ----

static long do_read(int fd, void *buf, size_t size)
{
	if (!is_open(fd)) return -EBADF;
	long kind = os(SYS_KIND, fd, 0, 0);
	if (kind == KIND_SERIAL && (status_flags(fd) & O_ACCMODE) != O_WRONLY)
		return __rpi4os_terminal_read(fd, buf, size, flags[fd].nonblock);
	if (kind == KIND_SOCKET) return __rpi4os_socket_read(fd, buf, size);
	if (kind == KIND_PIPE && flags[fd].nonblock && !(os(SYS_READY, fd, 0, 0) & READY_READ))
		return -EAGAIN;
	return ok(os(SYS_READ, fd, buf, size));
}

static long do_write(int fd, const void *buf, size_t size)
{
	if (!is_open(fd)) return -EBADF;
	long kind = os(SYS_KIND, fd, 0, 0);
	if (kind == KIND_SOCKET) return __rpi4os_socket_write(fd, buf, size);
	// A program that never reads should notice Ctrl+C too
	if (__rpi4os_interrupted()) return -EINTR;
	if (flags[fd].nonblock && kind == KIND_PIPE) {
		if (!(os(SYS_READY, fd, 0, 0) & READY_WRITE)) return -EAGAIN;
		if (size > 512) size = 512;	// That much surely fits
	}
	long result = os(SYS_WRITE, fd, buf, size);
	if (result == ERR_PIPE) __rpi4os_send_signal(SIGPIPE);
	return ok(result);
}

// For a socket, the pieces are one message
static long socket_pieces(long n, int fd, const struct iovec *v, int count)
{
	struct msghdr message = { .msg_iov = (void *)v, .msg_iovlen = count };
	return __rpi4os_socket_call(n, fd, (long)&message, 0, 0, 0, 0);
}

static long do_readv(int fd, const struct iovec *v, int count)
{
	long done = 0;
	if (__rpi4os_kind(fd) == KIND_SOCKET) return socket_pieces(SYS_recvmsg, fd, v, count);
	for (int i = 0; i < count; i++) {
		if (!v[i].iov_len) continue;
		// After the first bytes, don't wait for more
		if (done && os(SYS_KIND, fd, 0, 0) != KIND_FILE) break;
		long n = do_read(fd, v[i].iov_base, v[i].iov_len);
		if (n < 0) return done ? done : n;
		done += n;
		if ((size_t)n < v[i].iov_len) break;
	}
	return done;
}

static long do_writev(int fd, const struct iovec *v, int count)
{
	// Small pieces in one go, so that a line doesn't get mixed with what others print
	char together[512];
	size_t total = 0;
	if (__rpi4os_kind(fd) == KIND_SOCKET) return socket_pieces(SYS_sendmsg, fd, v, count);
	for (int i = 0; i < count; i++) total += v[i].iov_len;
	if (total <= sizeof together) {
		size_t n = 0;
		for (int i = 0; i < count; n += v[i++].iov_len)
			memcpy(together + n, v[i].iov_base, v[i].iov_len);
		return do_write(fd, together, total);
	}
	long done = 0;
	for (int i = 0; i < count; i++) {
		if (!v[i].iov_len) continue;
		long n = do_write(fd, v[i].iov_base, v[i].iov_len);
		if (n < 0) return done ? done : n;
		done += n;
		if ((size_t)n < v[i].iov_len) break;
	}
	return done;
}

// pread() and pwrite(), which leave the position as it is
static long do_at(int writing, int fd, void *buf, size_t size, long offset)
{
	if (!is_open(fd)) return -EBADF;
	if (offset < 0) return -EINVAL;
	long old = os(SYS_SEEK, fd, 0, SEEK_FROM_HERE);
	if (old < 0) return ok(old);
	long result = ok(os(SYS_SEEK, fd, offset, SEEK_FROM_START));
	if (result >= 0) result = writing ? do_write(fd, buf, size) : do_read(fd, buf, size);
	os(SYS_SEEK, fd, old, SEEK_FROM_START);
	return result;
}

// ---- Waiting ----

static long uptime(void) { return os(SYS_CLOCK, CLOCK_UPTIME, 0, 0); }

// Sleep until this uptime in microseconds, but not for long: the caller looks around again
// after it. Returns 1 if the time is over.
static int nap(long until, long longest)
{
	long left = until - uptime();
	if (left <= 0) return 1;
	if (left > longest) left = longest;
	os(SYS_SLEEP, (left + 999) / 1000, 0, 0);
	return 0;
}

#define FOREVER (1L << 62)

// From a struct timespec for how long, or 0 for ever, to an uptime
static long deadline(const struct timespec *ts)
{
	if (!ts) return FOREVER;
	if (ts->tv_sec > 1L << 40) return FOREVER;
	return uptime() + ts->tv_sec * 1000000 + (ts->tv_nsec + 999) / 1000;
}

static long do_sleep(int clock, int absolute, const struct timespec *ts, struct timespec *left)
{
	if (ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000 || ts->tv_sec < 0) return -EINVAL;
	long until = deadline(ts);
	if (absolute) {
		until = ts->tv_sec * 1000000 + (ts->tv_nsec + 999) / 1000;
		if (clock == CLOCK_REALTIME) until += uptime() - os(SYS_CLOCK, CLOCK_DATE, 0, 0);
	}
	// In one go if Ctrl+C simply ends us
	while (!nap(until, __rpi4os_catches() ? 20000 : 3600L * 1000000)) {
		if (!__rpi4os_interrupted()) continue;
		long us = until - uptime();
		if (us < 0) us = 0;
		if (left && !absolute) *left = (struct timespec){ us / 1000000, us % 1000000 * 1000 };
		return -EINTR;
	}
	return 0;
}

static int poll_once(struct pollfd *fds, nfds_t count)
{
	int found = 0;
	for (nfds_t i = 0; i < count; i++) {
		fds[i].revents = 0;
		if (fds[i].fd < 0) continue;
		if (!is_open(fds[i].fd)) {
			fds[i].revents = POLLNVAL;
		} else {
			int ready = os(SYS_READY, fds[i].fd, 0, 0);
			if (os(SYS_KIND, fds[i].fd, 0, 0) == KIND_SERIAL && __rpi4os_terminal_ready())
				ready |= READY_READ;
			if (ready & READY_READ) fds[i].revents |= fds[i].events & (POLLIN | POLLRDNORM);
			if (ready & READY_WRITE) fds[i].revents |= fds[i].events & (POLLOUT | POLLWRNORM);
			if (ready & READY_ERROR) fds[i].revents |= POLLERR;
			if (ready & READY_HANGUP) fds[i].revents |= POLLHUP;
		}
		found += fds[i].revents != 0;
	}
	return found;
}

static long do_poll(struct pollfd *fds, nfds_t count, const struct timespec *ts, const unsigned long *mask)
{
	long until = deadline(ts), seen = os(SYS_CHANGE, -1, 0, 0), result;
	unsigned long old = __rpi4os_set_mask(mask ? *mask : __rpi4os_mask());
	while (1) {
		if (__rpi4os_interrupted()) { result = -EINTR; break; }
		if ((result = poll_once(fds, count)) != 0) break;
		long left = until - uptime();
		if (left <= 0) break;
		// Until something changes. Not everything is announced, so not for longer than this.
		seen = os(SYS_CHANGE, seen, left < 100000 ? (left + 999) / 1000 : 100, 0);
	}
	if (mask) __rpi4os_set_mask(old);
	return result;
}

static long do_select(int count, fd_set *r, fd_set *w, fd_set *e, const struct timespec *ts, const unsigned long **mask)
{
	struct pollfd fds[FDS];
	int used = 0;
	if (count < 0) return -EINVAL;
	for (int i = 0; i < count && i < FD_SETSIZE; i++) {
		int events = (r && FD_ISSET(i, r) ? POLLIN : 0) | (w && FD_ISSET(i, w) ? POLLOUT : 0);
		if (!events && !(e && FD_ISSET(i, e))) continue;
		if (!is_open(i)) return -EBADF;
		fds[used++] = (struct pollfd){ .fd = i, .events = events };
	}
	long result = do_poll(fds, used, ts, mask ? *mask : 0);
	if (result < 0) return result;
	if (r) FD_ZERO(r);
	if (w) FD_ZERO(w);
	if (e) FD_ZERO(e);
	int bits = 0;
	for (int i = 0; i < used; i++) {
		// If the connection is gone, reading and writing don't wait either
		int got = fds[i].revents, want = fds[i].events;
		if (want & POLLIN && got & (POLLIN | POLLERR | POLLHUP)) { FD_SET(fds[i].fd, r); bits++; }
		if (want & POLLOUT && got & (POLLOUT | POLLERR)) { FD_SET(fds[i].fd, w); bits++; }
	}
	return bits;
}

// Locks. With one thread, nobody else can unlock, so waiting only ends when the time is over.
static long do_futex(int *address, int operation, int value, const struct timespec *ts)
{
	int command = operation & 127;
	if (command != FUTEX_WAIT) return command == FUTEX_WAKE ? 0 : -ENOSYS;
	if (*(volatile int *)address != value) return -EAGAIN;
	long until = deadline(ts);
	while (!nap(until, 20000))
		if (__rpi4os_interrupted()) return -EINTR;
	return -ETIMEDOUT;
}

// ---- Time ----

static long clock_us(int clock)
{
	switch (clock) {
	case CLOCK_REALTIME:
	case CLOCK_REALTIME_COARSE:
	case CLOCK_TAI: return os(SYS_CLOCK, CLOCK_DATE, 0, 0);
	case CLOCK_MONOTONIC:
	case CLOCK_MONOTONIC_RAW:
	case CLOCK_MONOTONIC_COARSE:
	case CLOCK_BOOTTIME: return uptime();
	case CLOCK_PROCESS_CPUTIME_ID:
	case CLOCK_THREAD_CPUTIME_ID: return os(SYS_CLOCK, CLOCK_PROGRAM, 0, 0);
	}
	return -EINVAL;
}

static long get_clock(int clock, struct timespec *ts)
{
	long us = clock_us(clock);
	if (us < 0) return us;
	if (ts) *ts = (struct timespec){ us / 1000000, us % 1000000 * 1000 };
	return 0;
}

static long do_rusage(int who, long *usage)
{
	// Times as struct timeval: 2 for the program and 2 for the kernel on its behalf, which
	// isn't counted apart. Then 14 other numbers.
	memset(usage, 0, 18 * sizeof *usage);
	if (who == RUSAGE_CHILDREN) return 0;
	long us = os(SYS_CLOCK, CLOCK_PROGRAM, 0, 0);
	usage[0] = us / 1000000;
	usage[1] = us % 1000000;
	return 0;
}

// ---- Memory ----

static long do_map(size_t size, int protection, int f, int fd, long offset)
{
	if (!size) return -EINVAL;
	if (f & MAP_FIXED) return -ENOMEM;
	if (protection & PROT_EXEC) return -EACCES;
	if (!(f & MAP_ANON)) {
		if (!is_open(fd)) return -EBADF;
		// This is a copy of the file, so others wouldn't see what we write
		if ((f & MAP_TYPE) != MAP_PRIVATE && protection & PROT_WRITE) return -ENODEV;
	}
	long address = os(SYS_MAP, size, 0, 0);
	if (address < 0) return ok(address);
	for (size_t done = 0; !(f & MAP_ANON) && done < size; ) {
		long n = do_at(0, fd, (char *)address + done, size - done, offset + done);
		if (n < 0) {
			os(SYS_UNMAP, address, size, 0);
			return n;
		}
		if (n == 0) break;
		done += n;
	}
	return address;
}

static long do_remap(unsigned long address, size_t old_size, size_t new_size)
{
	// pthread_getattr_np() tries this on the stack to find out how big it is. ENOMEM means
	// that there is memory. The page before it is always empty.
	unsigned long stack = PROCESS_TOP - __rpi4os_stack_size();
	if (address >= stack) return -ENOMEM;
	if (address >= stack - 4096) return -EFAULT;
	old_size = old_size + 4095 & -4096UL;
	new_size = new_size + 4095 & -4096UL;
	if (new_size > old_size) return -ENOMEM;	// realloc() copies it then
	if (new_size < old_size) {
		long result = os(SYS_UNMAP, address + new_size, old_size - new_size, 0);
		if (result < 0) return -EFAULT;
	}
	return address;
}

static long do_limit(int resource, const struct rlimit *new, struct rlimit *old)
{
	if (resource < 0 || resource >= RLIM_NLIMITS) return -EINVAL;
	unsigned long value = resource == RLIMIT_STACK ? __rpi4os_stack_size() :
		resource == RLIMIT_NOFILE ? FDS : resource == RLIMIT_CORE ? 0 :
		resource == RLIMIT_NPROC ? 16 : RLIM_INFINITY;
	if (old) old->rlim_cur = old->rlim_max = value;
	return new && new->rlim_cur > value ? -EPERM : 0;
}

// ---- Other programs ----

// What the next program that we start gets as its environment
static long set_environment(char *const envp[])
{
	char text[ENVIRONMENT_MAX];
	size_t used = 0;
	for (; envp && *envp; envp++) {
		size_t size = strlen(*envp) + 1;
		if (size > sizeof text - used) return -E2BIG;
		memcpy(text + used, *envp, size);
		used += size;
	}
	return ok(os(SYS_SETENV, text, used, 0));
}

long __rpi4os_spawn(const char *user_path, char *const argv[], char *const envp[], const int user_fds[3])
{
	WITH_PATH(path, AT_FDCWD, user_path);
	int fds[3];
	for (int i = 0; i < 3; i++) {
		fds[i] = user_fds[i];
		if (!is_open(fds[i])) return -EBADF;
	}
	long error = set_environment(envp);
	if (error) return error;
	// The program gets the keyboard if its input is the keyboard. Then Ctrl+C stops it, and
	// us too, unless we ignore or handle that. The shell works the same way.
	int options = SPAWN_FILES;
	if (os(SYS_KIND, fds[0], 0, 0) == KIND_SERIAL)
		options |= SPAWN_KEYBOARD | (__rpi4os_catches() ? SPAWN_SURVIVE : 0);
	static char *const no_args[] = { "", 0 };
	if (!argv || !argv[0]) argv = no_args;
	long id = rpi4os_call(SYS_SPAWN, (long)path, (long)argv, options, (long)fds);
	if (id != ERR_NOT_PROGRAM) return ok(id);

	// A script says in its first line which program runs it
	char line[256];
	long fd = os(SYS_OPEN, path, OPEN_READ, 0);
	if (fd < 0) return ok(fd);
	long n = os(SYS_READ, fd, line, sizeof line - 1);
	os(SYS_CLOSE, fd, 0, 0);
	if (n < 3 || line[0] != '#' || line[1] != '!') return -ENOEXEC;
	line[n] = 0;
	line[strcspn(line, "\n")] = 0;
	char *program = line + 2 + strspn(line + 2, " \t");
	char *option = program + strcspn(program, " \t");
	if (*option) *option++ = 0;
	option += strspn(option, " \t");

	size_t count = 0, used = 0;
	while (argv[count]) count++;
	if (count > 500) return -E2BIG;
	char *args[count + 4];
	args[used++] = program;
	if (*option) args[used++] = option;
	args[used++] = path;
	for (size_t i = 1; i < count; i++) args[used++] = argv[i];
	args[used] = 0;
	return ok(rpi4os_call(SYS_SPAWN, (long)program, (long)args, options, (long)fds));
}

int __rpi4os_status(const process_end_t *end)
{
	return end->reason == END_EXIT ? (end->code & 255) << 8 : end->reason == END_FAULT ? SIGSEGV :
		end->reason == END_CTRL_C ? SIGINT : SIGKILL;
}

static long do_wait(int pid, int *status, int options, long *usage)
{
	process_end_t end;
	if (options & ~(WNOHANG | WUNTRACED | WCONTINUED)) return -EINVAL;
	long id = os(SYS_WAIT, pid > 0 ? pid : WAIT_ANY, &end, options & WNOHANG ? WAIT_NOTHING : 0);
	if (id == ERR_NO_TASK) return -ECHILD;
	if (id > 0 && status) *status = __rpi4os_status(&end);
	if (id > 0 && usage) do_rusage(RUSAGE_CHILDREN, usage);
	return ok(id);
}

static long do_kill(int pid, int signal)
{
	if (signal < 0 || signal >= _NSIG) return -EINVAL;
	int self = os(SYS_GETPID, 0, 0, 0);
	if (pid == self || pid == 0) {
		if (signal) __rpi4os_send_signal(signal);
		return 0;
	}
	if (pid < 0) return -ESRCH;
	// Another program can't handle a signal, so all that are for it end it
	if (signal && signal != SIGCHLD && signal != SIGCONT && signal != SIGWINCH) {
		long result = os(SYS_KILL, pid, 0, 0);
		return result > 0 ? 0 : ok(result);
	}
	task_info_t tasks[32];
	long count = os(SYS_TASKS, tasks, 32, 0);
	for (long i = 0; i < count && i < 32; i++)
		if (tasks[i].id == (unsigned)pid) return 0;
	return -ESRCH;
}

static long parent_id(void)
{
	task_info_t tasks[32];
	long count = os(SYS_TASKS, tasks, 32, 0), self = os(SYS_GETPID, 0, 0, 0);
	for (long i = 0; i < count && i < 32; i++)
		if (tasks[i].id == self) return tasks[i].parent;
	return 0;
}

static _Noreturn void do_exit(int code)
{
	while (1) os(SYS_EXIT, code & 255, 0, 0);
}

// The closest thing here to what execve() does: run the program, and end when it does
static long do_exec(const char *path, char *const argv[], char *const envp[])
{
	long id = __rpi4os_spawn(path, argv, envp, (const int[3]){ 0, 1, 2 });
	if (id < 0) return id;
	process_end_t end;
	os(SYS_WAIT, id, &end, 0);
	do_exit(end.reason == END_EXIT ? end.code : 128 + __rpi4os_status(&end));
}

// ---- The system ----

static long do_uname(struct utsname *u)
{
	memset(u, 0, sizeof *u);
	strcpy(u->sysname, "RPi4OS");
	strcpy(u->nodename, "rpi4");
	strcpy(u->release, "1.0");
	strcpy(u->version, "1");
	strcpy(u->machine, "aarch64");
	return 0;
}

static long do_sysinfo(struct sysinfo *s)
{
	system_info_t info;
	os(SYS_INFO, &info, 0, 0);
	memset(s, 0, sizeof *s);
	s->uptime = info.uptime / 1000000;
	s->totalram = info.pages;
	s->freeram = info.pages_free;
	s->mem_unit = info.page_size;
	s->procs = os(SYS_TASKS, 0, 0, 0);
	return 0;
}

static long do_affinity(size_t size, unsigned char *set)
{
	system_info_t info;
	if (size < 8) return -EINVAL;
	os(SYS_INFO, &info, 0, 0);
	memset(set, 0, 8);
	for (int i = 0; i < SYSTEM_CORES; i++) if (info.core[i].online) set[0] |= 1 << i;
	return 8;
}

// Numbers that are different every time, but not good enough for secrets: the kernel has no
// source of real random ones. This is the "splitmix64" generator.
static long do_random(unsigned char *buf, size_t size)
{
	static uint64_t state;
	state ^= os(SYS_CLOCK, CLOCK_DATE, 0, 0) ^ (uint64_t)os(SYS_GETPID, 0, 0, 0) << 48;
	for (size_t i = 0; i < size; ) {
		uint64_t x = (state += 0x9E3779B97F4A7C15);
		x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9;
		x = (x ^ x >> 27) * 0x94D049BB133111EB;
		x ^= x >> 31;
		for (int b = 0; b < 8 && i < size; b++, x >>= 8) buf[i++] = x;
	}
	return size;
}

static long do_sync(void)
{
	// The kernel writes everything to the SD card when a program closes a file
	long fd = os(SYS_OPEN, PATH_NULL, OPEN_READ, 0);
	if (fd >= 0) os(SYS_CLOSE, fd, 0, 0);
	return 0;
}

static long do_pipe(int *fds, int f)
{
	int got[2];
	long result = os(SYS_PIPE, got, 0, 0);
	if (result < 0) return ok(result);
	for (int i = 0; i < 2; i++) {
		fds[i] = give(got[i]);
		if (fds[i] >= 0) flags[fds[i]].nonblock = !!(f & O_NONBLOCK);
	}
	return 0;
}

// ---- All of them ----

static long do_call(long n, long a, long b, long c, long d, long e, long f)
{
	switch (n) {
	// Files
	case SYS_openat:     return do_open(a, (void *)b, c);
	case SYS_close:      return do_close(a);
	case SYS_read:       return do_read(a, (void *)b, c);
	case SYS_write:      return do_write(a, (void *)b, c);
	case SYS_readv:      return do_readv(a, (void *)b, c);
	case SYS_writev:     return do_writev(a, (void *)b, c);
	case SYS_pread64:    return do_at(0, a, (void *)b, c, d);
	case SYS_pwrite64:   return do_at(1, a, (void *)b, c, d);
	case SYS_lseek:      return is_open(a) ? ok(os(SYS_SEEK, a, b, c)) : -EBADF;
	case SYS_fstat:      return stat_fd(a, (void *)b);
	case SYS_newfstatat: return stat_path(a, (void *)b, (void *)c, d);
	case SYS_faccessat:  return do_access(a, (void *)b, c);
	case SYS_unlinkat:   return do_unlink(a, (void *)b, c);
	case SYS_renameat:   return do_rename(a, (void *)b, c, (void *)d, 0);
	case SYS_renameat2:  return do_rename(a, (void *)b, c, (void *)d, e);
	case SYS_utimensat:  return do_utimens(a, (void *)b, (void *)c);
	case SYS_truncate:   return do_truncate((void *)a, b);
	case SYS_ftruncate:  return do_resize(a, b);
	case SYS_fallocate:  return do_allocate(a, b, c, d);
	case SYS_getdents64: return do_getdents(a, (void *)b, c);
	case SYS_dup:        return copy_fd(a, 0, 0, 1);
	case SYS_dup3:       return a == b ? -EINVAL : copy_fd(a, b, 1, !(c & O_CLOEXEC));
	case SYS_fcntl:      return do_fcntl(a, b, c);
	case SYS_pipe2:      return do_pipe((void *)a, b);
	case SYS_ioctl:      return do_ioctl(a, b, (void *)c);
	case SYS_ppoll:      return do_poll((void *)a, b, (void *)c, (void *)d);
	case SYS_pselect6:   return do_select(a, (void *)b, (void *)c, (void *)d, (void *)e, (void *)f);
	case SYS_fsync:
	case SYS_fdatasync:
		if (!is_open(a)) return -EBADF;
		// fall through
	case SYS_sync:       return do_sync();
	case SYS_flock:
	case SYS_fadvise64:  return is_open(a) ? 0 : -EBADF;
	case SYS_mkdirat: {
		WITH_PATH(path, a, (void *)b);
		return ok(os(SYS_MAKEDIR, path, 0, 0));
	}
	case SYS_chdir: {
		WITH_PATH(path, AT_FDCWD, (void *)a);
		return ok(os(SYS_CHDIR, path, 0, 0));
	}
	case SYS_fchdir: {
		WITH_PATH(path, a, ".");
		return ok(os(SYS_CHDIR, path, 0, 0));
	}
	case SYS_getcwd: {
		long length = os(SYS_GETDIR, a, b, 0);
		return length == ERR_TOO_BIG ? -ERANGE : length < 0 ? ok(length) : length + 1;
	}
	case SYS_statfs: {
		struct kstat st;
		long result = stat_path(AT_FDCWD, (void *)a, &st, 0);
		return result ? result : do_statfs((void *)b, st.st_dev - 1);
	}
	case SYS_fstatfs: {
		struct kstat st;
		long result = stat_fd(a, &st);
		return result ? result : do_statfs((void *)b, st.st_dev - 1);
	}

	// There are no links, users or permissions
	case SYS_readlinkat: {
		struct kstat st;
		long result = stat_path(a, (void *)b, &st, 0);
		return result ? result : -EINVAL;
	}
	case SYS_linkat:
	case SYS_symlinkat:
	case SYS_mknodat:    return -EPERM;
	case SYS_fchmodat:
	case SYS_fchownat:   return do_access(a, (void *)b, F_OK);
	case SYS_fchmod:
	case SYS_fchown:     return is_open(a) ? 0 : -EBADF;
	case SYS_umask: {
		static int mask = 022;
		int old = mask;
		mask = a & 0777;
		return old;
	}
	case SYS_getuid:
	case SYS_geteuid:
	case SYS_getgid:
	case SYS_getegid:
	case SYS_getgroups:
	case SYS_setuid:
	case SYS_setgid:
	case SYS_setreuid:
	case SYS_setregid:
	case SYS_setresuid:
	case SYS_setresgid:
	case SYS_setgroups:  return 0;

	// Memory. malloc() uses mmap() if brk() fails.
	case SYS_brk:        return 0;
	case SYS_mmap:       return do_map(b, c, d, e, f);
	case SYS_munmap:     return ok(os(SYS_UNMAP, a, b, 0)) ? -EINVAL : 0;
	case SYS_mremap:     return do_remap(a, b, c);
	case SYS_mprotect:
	case SYS_msync:
	case SYS_mlock:
	case SYS_munlock:    return 0;
	case SYS_madvise:    return c == MADV_DONTNEED ? -EINVAL : 0;
	case SYS_prlimit64:  return do_limit(b, (void *)c, (void *)d);

	// Time
	case SYS_clock_gettime: return get_clock(a, (void *)b);
	case SYS_clock_settime: {
		const struct timespec *ts = (void *)b;
		if (a != CLOCK_REALTIME || ts->tv_sec < 0) return -EINVAL;
		return ok(os(SYS_SETCLOCK, ts->tv_sec * 1000000 + ts->tv_nsec / 1000, 0, 0));
	}
	case SYS_clock_getres: {
		if (clock_us(a) < 0) return -EINVAL;
		if (b) *(struct timespec *)b = (struct timespec){ 0, 1000 };
		return 0;
	}
	case SYS_gettimeofday: {
		long us = os(SYS_CLOCK, CLOCK_DATE, 0, 0);
		if (a) *(struct timeval *)a = (struct timeval){ us / 1000000, us % 1000000 };
		return 0;
	}
	case SYS_nanosleep:  return do_sleep(CLOCK_MONOTONIC, 0, (void *)a, (void *)b);
	case SYS_clock_nanosleep: return do_sleep(a, b & TIMER_ABSTIME, (void *)c, (void *)d);
	case SYS_getrusage:  return do_rusage(a, (void *)b);
	case SYS_times: {
		// In 1/100 s
		if (a) *(struct tms *)a = (struct tms){ os(SYS_CLOCK, CLOCK_PROGRAM, 0, 0) / 10000 };
		return uptime() / 10000;
	}

	// This program and others
	case SYS_exit:
	case SYS_exit_group: do_exit(a);
	case SYS_getpid:
	case SYS_gettid:
	case SYS_set_tid_address:
	case SYS_setsid:     return os(SYS_GETPID, 0, 0, 0);
	case SYS_getpgid:
	case SYS_getsid:     return a ? a : os(SYS_GETPID, 0, 0, 0);
	case SYS_setpgid:    return 0;
	case SYS_getppid:    return parent_id();
	case SYS_wait4:      return do_wait(a, (void *)b, c, (void *)d);
	case SYS_execve:     return do_exec((void *)a, (void *)b, (void *)c);
	case SYS_sched_yield: return os(SYS_YIELD, 0, 0, 0);
	case SYS_futex:      return do_futex((void *)a, b, c, (void *)d);

	// Signals
	case SYS_kill:       return do_kill(a, b);
	case SYS_tkill:      return do_kill(a, b);
	case SYS_tgkill:     return do_kill(b, c);
	case SYS_rt_sigaction: return __rpi4os_sigaction(a, (void *)b, (void *)c);
	case SYS_rt_sigprocmask: return __rpi4os_sigprocmask(a, (void *)b, (void *)c);
	case SYS_rt_sigpending: return __rpi4os_sigpending((void *)a);
	case SYS_rt_sigsuspend: {
		long result = do_poll(0, 0, 0, (void *)a);
		return result ? result : -EINTR;
	}
	case SYS_sigaltstack: return 0;

	// The system
	case SYS_uname:      return do_uname((void *)a);
	case SYS_sysinfo:    return do_sysinfo((void *)a);
	case SYS_getrandom:  return do_random((void *)a, b);
	case SYS_sched_getaffinity: return do_affinity(b, (void *)c);
	}
	return __rpi4os_socket_call(n, a, b, c, d, e, f);
}

long __rpi4os_syscall(long n, long a, long b, long c, long d, long e, long f)
{
	__rpi4os_busy++;
	long result = do_call(n, a, b, c, d, e, f);
	__rpi4os_busy--;
	return result;
}
