// rpi4os_termlib.c - The functions of a terminal library that vim needs
//
// Elsewhere, that library has a database of all terminals. Here, vim uses its own table for xterm
// (builtin_xterm in term.c), so tgetent() says that it knows none.

#include <stdio.h>
#include <string.h>

int tgetent(char *buffer, const char *name) { return 0; }
int tgetnum(const char *what) { return -1; }
int tgetflag(const char *what) { return 0; }
char *tgetstr(const char *what, char **area) { return 0; }

int tputs(const char *text, int lines, int (*put)(int))
{
	while (*text) put((unsigned char)*text++);
	return 0;
}

// Fills in the two numbers in a text such as "\033[%i%d;%dH". %i means that they start at 1.
char *tgoto(const char *format, int column, int row)
{
	// The entry that turns the mouse on or off is for newer libraries, and has this at the end
	static const char on_or_off[] = "?%p1%{1}%=%th%el%;";
	static char result[64];
	int numbers[2] = { row, column }, next = 0;
	size_t used = 0;
	for (; format && *format && used < sizeof result - 12; format++) {
		if (*format != '%') {
			result[used++] = *format;
		} else if (*++format == 'i') {
			numbers[0]++;
			numbers[1]++;
		} else if (*format == 'd') {
			used += sprintf(result + used, "%d", numbers[next]);
			next = 1;
		} else if (*format == '%') {
			result[used++] = '%';
		} else if (!strncmp(format, on_or_off, sizeof on_or_off - 1)) {
			result[used++] = row ? 'h' : 'l';
			format += sizeof on_or_off - 2;
		} else {
			break;
		}
	}
	result[used] = 0;
	return result;
}
