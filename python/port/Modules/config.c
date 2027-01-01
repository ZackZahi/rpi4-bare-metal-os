// config.c - The modules in C that are part of the python program itself. That is all of them, because
// the OS can't load code at run time.
//
// Python's makesetup script makes this file for other systems. What isn't here, because it needs
// something that the OS doesn't have or a library that isn't there: _bz2, _ctypes, _curses, _dbm,
// _gdbm, _hashlib and _ssl (OpenSSL), _lzma, _multiprocessing, _posixshmem, _posixsubprocess (fork),
// _remote_debugging, _sqlite3, _tkinter, _uuid, _zstd, readline and syslog. And those that are only
// for testing Python.
//
// A new one also needs its source file in python.mk.

#include "Python.h"

#define MODULES(X) \
    X(_abc) X(_asyncio) X(_bisect) X(_blake2) X(_codecs) X(_codecs_cn) X(_codecs_hk) \
    X(_codecs_iso2022) X(_codecs_jp) X(_codecs_kr) X(_codecs_tw) X(_collections) X(_csv) \
    X(_datetime) X(_decimal) X(_elementtree) X(_functools) X(_heapq) X(_hmac) \
    X(_interpchannels) X(_interpqueues) X(_interpreters) X(_io) X(_json) X(_locale) X(_lsprof) \
    X(_math_integer) X(_md5) X(_multibytecodec) X(_opcode) X(_operator) X(_pickle) X(_queue) \
    X(_random) X(_sha1) X(_sha2) X(_sha3) X(_signal) X(_socket) X(_sre) X(_stat) X(_statistics) \
    X(_struct) X(_suggestions) X(_symtable) X(_sysconfig) X(_thread) X(_tracemalloc) X(_types) \
    X(_typing) X(_weakref) X(_zoneinfo) X(array) X(atexit) X(binascii) X(cmath) X(errno) \
    X(faulthandler) X(fcntl) X(grp) X(itertools) X(math) X(mmap) X(posix) X(pwd) X(pyexpat) \
    X(resource) X(select) X(termios) X(time) X(unicodedata) X(zlib)

#define DECLARE(name) extern PyObject *PyInit_##name(void);
#define ENTRY(name) { #name, PyInit_##name },

MODULES(DECLARE)

// These are in Python's core
DECLARE(_imp)
DECLARE(gc)
DECLARE(_ast)
DECLARE(_tokenize)
DECLARE(_contextvars)
DECLARE(_string)
extern PyObject *PyMarshal_Init(void);
extern PyObject *_PyWarnings_Init(void);

struct _inittab _PyImport_Inittab[] = {
	MODULES(ENTRY)
	ENTRY(_imp)
	ENTRY(gc)
	ENTRY(_ast)
	ENTRY(_tokenize)
	ENTRY(_contextvars)
	ENTRY(_string)
	{ "marshal", PyMarshal_Init },
	{ "_warnings", _PyWarnings_Init },
	{ "builtins", NULL },
	{ "sys", NULL },
	{ 0, 0 }
};
