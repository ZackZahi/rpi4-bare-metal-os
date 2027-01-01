// signal.c - Signals, as far as a program can have them without help from the kernel
//
// A program can send them to itself, with raise() or abort(). And Ctrl+C is SIGINT. If the
// program doesn't handle that, the kernel ends it. If it does, then Ctrl+C is a key like any
// other, and the library looks for it in every call that reads, writes, sleeps or waits. While the
// program calculates, the kernel interrupts it and calls __rpi4os_on_ctrl_c().

#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <string.h>
#include "syscall.h"
#include "ksigaction.h"
#include "private.h"

#define BIT(signal) (1UL << ((signal) - 1))

static struct k_sigaction actions[_NSIG];
static unsigned long blocked, waiting;	// waiting: sent while blocked
static int restart = 1;			// The last handler wants the system call to go on

static int ignored(int signal)
{
	void (*handler)(int) = actions[signal].handler;
	return handler == SIG_IGN || (handler == SIG_DFL && (signal == SIGCHLD || signal == SIGCONT ||
		signal == SIGURG || signal == SIGWINCH || signal == SIGTSTP || signal == SIGTTIN ||
		signal == SIGTTOU));
}

static void deliver(int signal)
{
	struct k_sigaction action = actions[signal];
	if (ignored(signal)) return;
	if (action.handler == SIG_DFL)
		while (1) os(SYS_EXIT, 128 + signal, 0, 0);

	unsigned long old = blocked, mask;
	memcpy(&mask, action.mask, sizeof mask);
	blocked |= mask;
	if (!(action.flags & SA_NODEFER)) blocked |= BIT(signal);
	if (action.flags & SA_RESETHAND) actions[signal].handler = SIG_DFL;
	if (!(action.flags & SA_RESTART)) restart = 0;
	// The handler can calculate for long too, or leave with longjmp()
	int busy = __rpi4os_busy;
	__rpi4os_busy = 0;
	if (action.flags & SA_SIGINFO) {
		siginfo_t info = { .si_signo = signal };
		ucontext_t context = { 0 };
		((void (*)(int, siginfo_t *, void *))action.handler)(signal, &info, &context);
	} else {
		action.handler(signal);
	}
	__rpi4os_busy = busy;
	__rpi4os_set_mask(old);
}

static void deliver_waiting(void)
{
	unsigned long now;
	while ((now = waiting & ~blocked)) {
		int signal = __builtin_ctzl(now) + 1;
		waiting &= ~BIT(signal);
		deliver(signal);
	}
}

void __rpi4os_send_signal(int signal)
{
	if (blocked & BIT(signal)) waiting |= BIT(signal);
	else deliver(signal);
}

int __rpi4os_catches(void)
{
	return actions[SIGINT].handler != SIG_DFL || blocked & BIT(SIGINT);
}

int __rpi4os_interrupted(void)
{
	if (!__rpi4os_catches() || __rpi4os_raw_keys()) return 0;
	// Other keys must stay in the kernel: if this program never reads them, they are for the
	// next one
	if (os(SYS_READKEY, KEY_ONLY_CTRL_C, 0, 0) != KEY_CTRL_C) return 0;
	__rpi4os_forget_line();
	restart = 1;
	__rpi4os_send_signal(SIGINT);
	return !restart;
}

volatile int __rpi4os_busy;

// The kernel calls __rpi4os_on_ctrl_c in aarch64/on_ctrl_c.s, and that calls this, at any moment
hidden void __rpi4os_notice_ctrl_c(void)
{
	// If the library is busy, it looks for Ctrl+C itself, or the kernel calls this again soon
	if (__rpi4os_busy) return;
	int old = errno;
	__rpi4os_interrupted();
	errno = old;
}

hidden void __rpi4os_on_ctrl_c(void);

void __rpi4os_update_catch(void)
{
	static int told, told_function;
	int function = __rpi4os_catches() && !__rpi4os_raw_keys() && !(blocked & BIT(SIGINT));
	int now = __rpi4os_catches() || __rpi4os_raw_keys();
	if (function != told_function) {
		told_function = function;
		os(SYS_ONCTRLC, function ? __rpi4os_on_ctrl_c : 0, 0, 0);
	}
	if (now == told) return;
	told = now;
	os(SYS_CATCH, now, 0, 0);
}

unsigned long __rpi4os_mask(void) { return blocked; }

unsigned long __rpi4os_set_mask(unsigned long mask)
{
	unsigned long old = blocked;
	blocked = mask & ~(BIT(SIGKILL) | BIT(SIGSTOP));
	deliver_waiting();
	__rpi4os_update_catch();
	return old;
}

long __rpi4os_sigaction(int signal, const struct k_sigaction *new, struct k_sigaction *old)
{
	if (signal < 1 || signal >= _NSIG) return -EINVAL;
	if (new && (signal == SIGKILL || signal == SIGSTOP)) return -EINVAL;
	struct k_sigaction previous = actions[signal];
	if (new) {
		actions[signal] = *new;
		if (signal == SIGINT) __rpi4os_update_catch();
	}
	if (old) *old = previous;
	return 0;
}

long __rpi4os_sigprocmask(int how, const unsigned long *new, unsigned long *old)
{
	unsigned long previous = blocked;
	if (new) {
		if (how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK) return -EINVAL;
		__rpi4os_set_mask(how == SIG_BLOCK ? blocked | *new :
			how == SIG_UNBLOCK ? blocked & ~*new : *new);
	}
	if (old) *old = previous;
	return 0;
}

long __rpi4os_sigpending(unsigned long *set)
{
	*set = waiting;
	return 0;
}
