// terminal.c - The keyboard and the screen as a Unix terminal
//
// Normally the kernel lets the user type a line (console.c in the kernel), and this only
// passes it on. But a program can change how that works with tcsetattr(), or handle
// Ctrl+C. Then this reads single keys and does the rest.

#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include "syscall.h"
#include "private.h"

static struct termios settings = {
	.c_iflag = ICRNL | IXON,
	.c_oflag = OPOST | ONLCR,
	.c_cflag = B115200 | CS8 | CREAD,
	.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN,
	.c_cc = { [VINTR] = 3, [VQUIT] = 28, [VERASE] = 127, [VKILL] = 21, [VEOF] = 4, [VMIN] = 1,
		[VSTART] = 17, [VSTOP] = 19, [VSUSP] = 26 },
	.__c_ispeed = B115200, .__c_ospeed = B115200,
};

// Keys that were typed, but that the program hasn't asked for yet
static unsigned char keys[1024];
static unsigned first, count;

// What is left of a line that was longer than what the program asked for
static char line[1024];
static unsigned line_used, line_next;

int __rpi4os_raw_keys(void) { return !(settings.c_lflag & ISIG); }
int __rpi4os_terminal_ready(void) { return count > 0 || line_next < line_used; }

void __rpi4os_forget_line(void) { count = line_used = line_next = 0; }

// Get all the keys that the kernel still has
static void take_keys(void)
{
	while (count < sizeof keys) {
		long key = os(SYS_READKEY, KEY_NOWAIT, 0, 0);
		if (key < 0 || key == KEY_NONE) break;
		if (key == KEY_CTRL_C && settings.c_lflag & ISIG) {
			count = 0;	// As on Unix, what was typed before it is dropped
			__rpi4os_send_signal(SIGINT);
		} else {
			keys[(first + count++) % sizeof keys] = key;
		}
	}
}

void __rpi4os_forget_keys(void)
{
	take_keys();
	__rpi4os_forget_line();
}

// Wait for a key. wait: in ms, 0 to only look, below 0 for ever. Returns the key, -EAGAIN if
// the time is over, -EINTR after Ctrl+C or another error.
static int get_key(long wait)
{
	long until = os(SYS_CLOCK, CLOCK_UPTIME, 0, 0) + wait * 1000;
	while (count == 0) {
		long key = os(SYS_READKEY, wait < 0 ? 0 : KEY_NOWAIT, 0, 0);
		if (key < 0) return __rpi4os_result(key);
		if (key == KEY_CTRL_C && settings.c_lflag & ISIG) {
			if (settings.c_lflag & ECHO) os(SYS_WRITE, FD_OUTPUT, "^C", 2);
			line_used = line_next = 0;
			__rpi4os_send_signal(SIGINT);
			// Ignored, or blocked until later
			struct sigaction now;
			if (__rpi4os_mask() & 1UL << (SIGINT - 1)) continue;
			if (!sigaction(SIGINT, 0, &now) &&
				(now.sa_handler == SIG_IGN || now.sa_flags & SA_RESTART)) continue;
			return -EINTR;
		}
		if (key != KEY_NONE) {
			if (key == '\r' && settings.c_iflag & ICRNL) return '\n';
			return key;
		}
		if (os(SYS_CLOCK, CLOCK_UPTIME, 0, 0) >= until) return -EAGAIN;
		os(SYS_SLEEP, 5, 0, 0);
	}
	int key = keys[first];
	first = (first + 1) % sizeof keys;
	count--;
	return key == '\r' && settings.c_iflag & ICRNL ? '\n' : key;
}

static void echo(int key)
{
	char text[2] = { key, 0 };
	if (!(settings.c_lflag & ECHO) && !(key == '\n' && settings.c_lflag & ECHONL)) return;
	if ((unsigned)key < 32 && key != '\n' && key != '\t' && settings.c_lflag & ECHOCTL) {
		text[0] = '^';
		text[1] = key + 64;
	}
	os(SYS_WRITE, FD_OUTPUT, text, text[1] ? 2 : 1);
}

static void erase(unsigned *used)
{
	if (*used == 0) return;
	// A letter such as é is several bytes, and all but the first are 10xxxxxx
	while (--*used > 0 && (line[*used] & 0xC0) == 0x80);
	int wide = (unsigned char)line[*used] < 32 && settings.c_lflag & ECHOCTL;
	if (settings.c_lflag & ECHO) os(SYS_WRITE, FD_OUTPUT, "\b \b\b \b", wide ? 6 : 3);
}

// Let the user type and edit a line. Returns 0, or an error.
static int read_line(void)
{
	const unsigned char *cc = settings.c_cc;
	unsigned used = 0;
	while (1) {
		int key = get_key(-1);
		if (key < 0) return key;
		if (key == cc[VEOF] && cc[VEOF]) break;
		if ((key == cc[VERASE] && cc[VERASE]) || key == '\b') {
			erase(&used);
		} else if (key == cc[VKILL] && cc[VKILL]) {
			while (used > 0) erase(&used);
		} else if (key == '\n') {
			line[used++] = key;
			echo(key);
			break;
		} else if (used < sizeof line - 1) {
			line[used++] = key;
			echo(key);
		}
	}
	line_used = used;
	line_next = 0;
	return 0;
}

// Without ICANON: keys as they come. VMIN is how many to wait for, and VTIME for how long, in
// 1/10 s.
static long read_keys(char *buf, unsigned long size)
{
	unsigned long least = settings.c_cc[VMIN], n = 0;
	long wait = settings.c_cc[VTIME] * 100;
	if (least > size) least = size;
	while (n < size) {
		// With both, the time only starts after the first key
		int key = get_key(n >= least ? (least == 0 && n == 0 ? wait : 0) : wait && n ? wait : -1);
		if (key == -EAGAIN) break;
		if (key < 0) return n ? (long)n : key;
		buf[n++] = key;
		echo(key);
	}
	return n;
}

long __rpi4os_terminal_read(int fd, char *buf, unsigned long size, int nonblock)
{
	int lines = settings.c_lflag & ICANON;
	if (size == 0) return 0;
	if (line_next == line_used) {
		if (nonblock && !count && !(os(SYS_READY, fd, 0, 0) & READY_READ)) return -EAGAIN;
		const int usual = ISIG | ICANON | ECHO;
		if ((settings.c_lflag & usual) == usual && settings.c_iflag & ICRNL && !count &&
			!__rpi4os_catches()) {
			long result = os(SYS_READ, fd, buf, size);
			// The kernel doesn't read from 1 and 2, or a copy of those
			if (result != ERR_NOT_OPEN) return __rpi4os_result(result);
		}
		if (!lines) return read_keys(buf, size);
		int error = read_line();
		if (error) return error;
	}
	unsigned long n = line_used - line_next;
	if (n > size) n = size;
	memcpy(buf, line + line_next, n);
	line_next += n;
	return n;
}

static long set_settings(const struct termios *new)
{
	settings = *new;
	int translate = settings.c_oflag & OPOST && settings.c_oflag & ONLCR;
	os(SYS_RAWOUT, !translate, 0, 0);
	__rpi4os_update_catch();
	return 0;
}

// Ask the terminal on the serial port where its cursor is, after sending that to a corner that is
// surely too far away. The answer is ESC [ row ; column R. The screen on HDMI never answers. Returns
// 1 if there was an answer.
static int ask_size(unsigned *rows, unsigned *columns)
{
	static const char question[] = "\0337\033[9999;9999H\033[6n\0338";
	static int nobody;	// Only wait for that once
	static unsigned size[2];
	static long when;	// Some programs ask several times in a row
	int output = FD_OUTPUT;
	if (os(SYS_KIND, output, 0, 0) != KIND_SERIAL) output = FD_ERRORS;
	if (nobody || os(SYS_KIND, output, 0, 0) != KIND_SERIAL) return 0;
	if (when && os(SYS_CLOCK, CLOCK_UPTIME, 0, 0) - when < 500000) {
		*rows = size[0];
		*columns = size[1];
		return 1;
	}
	take_keys();		// What was typed before isn't the answer
	unsigned start = count;
	if (start > sizeof keys / 2) return 0;
	// In the background, nobody would get the answer. This makes no sense, so it changes
	// nothing, but the error says where we are.
	if (os(SYS_TEXTSIZE, 1, 0, 0) == ERR_KEYBOARD) return 0;
	os(SYS_WRITE, output, question, sizeof question - 1);

	long until = os(SYS_CLOCK, CLOCK_UPTIME, 0, 0) + 300000;
	while (1) {
		take_keys();
		// It can be between keys that the user types
		for (unsigned i = start; i < count; i++) {
			unsigned number[2] = { 0, 0 }, which = 0, n = i;
			#define KEY(n) ((n) < count ? keys[(first + (n)) % sizeof keys] : 0)
			if (KEY(n) != 27 || KEY(n + 1) != '[') continue;
			for (n += 2; which < 2; n++) {
				unsigned char key = KEY(n);
				if (key >= '0' && key <= '9' && number[which] < 1000)
					number[which] = number[which] * 10 + key - '0';
				else if (key != (which++ ? 'R' : ';'))
					break;
			}
			if (KEY(n - 1) != 'R' || which != 2 || number[0] < 2 || number[1] < 2) continue;
			for (; n < count; n++, i++) keys[(first + i) % sizeof keys] = KEY(n);
			count = i;
			*rows = size[0] = number[0];
			*columns = size[1] = number[1];
			when = os(SYS_CLOCK, CLOCK_UPTIME, 0, 0);
			return 1;
		}
		if (os(SYS_CLOCK, CLOCK_UPTIME, 0, 0) >= until) break;
		os(SYS_SLEEP, 2, 0, 0);
	}
	nobody = 1;
	return 0;
}

// The same text goes to the serial port and to the screen on HDMI, which can have another size.
// A program must only use what both have.
static long window_size(struct winsize *size)
{
	screen_info_t info;
	unsigned rows = 24, columns = 80;
	int screen = os(SYS_SCREEN, &info, 0, 0) >= 0;
	int serial = ask_size(&rows, &columns);
	memset(size, 0, sizeof *size);
	if (screen) {
		if (!serial || rows > info.rows) rows = info.rows;
		if (!serial || columns > info.columns) columns = info.columns;
		// For programs that use the second page of the screen, so that it scrolls in the
		// right place
		os(SYS_TEXTSIZE, rows, columns, 0);
		size->ws_xpixel = columns * (info.width / info.columns);
		size->ws_ypixel = rows * (info.height / info.rows);
	}
	size->ws_row = rows;
	size->ws_col = columns;
	return 0;
}

long __rpi4os_ioctl(int fd, int request, void *argument)
{
	if (os(SYS_KIND, fd, 0, 0) != KIND_SERIAL) return -ENOTTY;
	switch (request) {
	case TIOCGWINSZ: return window_size(argument);
	case TCGETS: *(struct termios *)argument = settings; return 0;
	case TCSETSF: __rpi4os_forget_keys(); // And then:
	case TCSETS:
	case TCSETSW: return set_settings(argument);
	case TCFLSH:
		if ((long)argument != TCOFLUSH) __rpi4os_forget_keys();
		return 0;
	case FIONREAD:
		if (!(settings.c_lflag & ICANON)) take_keys();
		*(int *)argument = count + line_used - line_next;
		return 0;
	case TIOCGPGRP:
	case TIOCGSID: *(int *)argument = os(SYS_GETPID, 0, 0, 0); return 0;
	case TIOCSPGRP:
	case TIOCSCTTY:
	case TCSBRK:
	case TCXONC: return 0;
	}
	return -EINVAL;
}
