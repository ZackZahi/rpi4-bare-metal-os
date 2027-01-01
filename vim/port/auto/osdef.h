// osdef.h - Functions that the C library's headers leave out. In musl, only those of a terminal
// library are missing: see rpi4os_termlib.c.

int tgetent(char *buffer, const char *name);
int tgetnum(const char *what);
int tgetflag(const char *what);
char *tgetstr(const char *what, char **area);
int tputs(const char *text, int lines, int (*put)(int));
char *tgoto(const char *format, int column, int row);
