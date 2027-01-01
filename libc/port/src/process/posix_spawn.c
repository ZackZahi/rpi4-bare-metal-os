// posix_spawn.c - Starts a program. Replaces musl's, which makes a copy of the running
// program first. system(), popen() and posix_spawnp() use this.

#define _GNU_SOURCE
#include <spawn.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include "syscall.h"
#include "fdop.h"
#include "../rpi4os/rpi4os_impl.h"

// fds[i]: what the program will have as i. mine[i]: we opened that, so close it afterwards.
struct plan {
	int fds[3], mine[3];
};

static void set_fd(struct plan *plan, int to, int fd, int mine)
{
	int old = plan->fds[to];
	int close_old = plan->mine[to];
	plan->fds[to] = fd;
	plan->mine[to] = mine;
	for (int i = 0; i < 3; i++) if (i != to && plan->fds[i] == old && close_old) {
		plan->mine[i] = 1;	// The other one closes it
		return;
	}
	if (close_old) __syscall(SYS_close, old);
}

static int apply(struct plan *plan, const struct fdop *op)
{
	int fd;
	switch (op->cmd) {
	case FDOP_CLOSE:
		// From 3 up, the program doesn't get them anyway
		if (op->fd > 2) return 0;
		fd = __sys_open("/dev/null", O_RDWR);
		if (fd < 0) return fd;
		set_fd(plan, op->fd, fd, 1);
		return 0;
	case FDOP_DUP2:
		if (op->fd > 2) return 0;
		fd = op->srcfd < 3 && op->srcfd >= 0 ? plan->fds[op->srcfd] : op->srcfd;
		if (__syscall(SYS_fcntl, fd, F_GETFD) < 0) return -EBADF;
		if (fd != plan->fds[op->fd]) set_fd(plan, op->fd, fd, 0);
		return 0;
	case FDOP_OPEN:
		fd = __sys_open(op->path, op->oflag, op->mode);
		if (fd < 0) return fd;
		if (op->fd > 2) __syscall(SYS_close, fd);
		else set_fd(plan, op->fd, fd, 1);
		return 0;
	case FDOP_CHDIR:
		return __syscall(SYS_chdir, op->path);
	case FDOP_FCHDIR:
		return __syscall(SYS_fchdir, op->fd);
	}
	return -EINVAL;
}

// For posix_spawnp(): look for the program in the folders of PATH
static long search(const char *name, char *const argv[], char *const envp[], const int fds[3])
{
	const char *path = getenv("PATH");
	size_t length = strlen(name);
	long result = -ENOENT;
	if (!path) path = "/bin";
	while (1) {
		char file[PATH_MAX];
		size_t n = strcspn(path, ":");
		if (n + length + 2 <= sizeof file) {
			memcpy(file, path, n);
			file[n] = '/';
			memcpy(file + n + !!n, name, length + 1);
			result = __rpi4os_spawn(file, argv, envp, fds);
			if (result != -ENOENT && result != -ENOTDIR) return result;
		}
		if (!path[n]) return result;
		path += n + 1;
	}
}

int posix_spawn(pid_t *restrict res, const char *restrict path,
	const posix_spawn_file_actions_t *fa,
	const posix_spawnattr_t *restrict attr,
	char *const argv[restrict], char *const envp[restrict])
{
	struct plan plan = { { 0, 1, 2 }, { 0 } };
	char folder[PATH_MAX];
	long result = 0;
	int moved = 0;

	if (fa && fa->__actions) {
		struct fdop *op;
		for (op = fa->__actions; op->next; op = op->next);
		for (; op && result >= 0; op = op->prev) {
			// It is for the program, but it gets its folder from us
			if (!moved && (op->cmd == FDOP_CHDIR || op->cmd == FDOP_FCHDIR)) {
				result = __syscall(SYS_getcwd, folder, sizeof folder);
				if (result < 0) break;
				moved = 1;
			}
			result = apply(&plan, op);
		}
	}
	if (result >= 0) {
		if (attr && attr->__fn && !strchr(path, '/'))
			result = search(path, argv, envp, plan.fds);
		else
			result = __rpi4os_spawn(path, argv, envp, plan.fds);
	}
	if (moved) __syscall(SYS_chdir, folder);
	for (int i = 0; i < 3; i++)
		if (plan.mine[i]) __syscall(SYS_close, plan.fds[i]);

	if (result < 0) return -result;
	if (res) *res = result;
	return 0;
}
