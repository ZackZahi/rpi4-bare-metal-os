// pathdef.c - Where vim looks for its files. Normally vim's Makefile writes this.

#include "vim.h"

char_u *default_vim_dir = (char_u *)"/usr/share/vim";
char_u *default_vimruntime_dir = (char_u *)"";
char_u *all_cflags = (char_u *)"tools/rpi4os-cc -O2";
char_u *all_lflags = (char_u *)"tools/rpi4os-cc";
char_u *compiled_user = (char_u *)"";
char_u *compiled_sys = (char_u *)"";
