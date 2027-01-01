// start.c - Makes what Linux puts on the stack of a new program (see crt_arch.h)

#include <elf.h>
#include "libc.h"
#include "rpi4os_impl.h"

extern hidden const Elf64_Ehdr __ehdr_start;

unsigned long __rpi4os_stack_size(void)
{
	const Elf64_Phdr *p = (void *)((char *)&__ehdr_start + __ehdr_start.e_phoff);
	for (int i = 0; i < __ehdr_start.e_phnum; i++)
		if (p[i].p_type == PT_GNU_STACK && p[i].p_memsz)
			return p[i].p_memsz + 4095 & -4096UL;
	return 65536;
}

// block: argc, the arguments, a 0, the environment, a 0, and pairs of a number and a value
hidden void __rpi4os_start(unsigned long *block, long argc, char **argv)
{
	// A program can't give its environment to one that it starts. So they all have this.
	static char *const defaults[] = { "PATH=/bin", "TERM=xterm-256color", "TMPDIR=/tmp", 0 };
	static char on_card[] = "HOME=/sd", in_ram[] = "HOME=/";
	static unsigned long random[2];

	file_info_t info;
	int card = rpi4os_call(SYS_PATHINFO, (long)"/sd", (long)&info, 0, 0) == 0;
	// Not good enough for secrets: the kernel has no source of real random numbers
	random[0] = rpi4os_call(SYS_CLOCK, CLOCK_DATE, 0, 0, 0) * 0x9E3779B97F4A7C15;
	random[1] = (rpi4os_call(SYS_CLOCK, CLOCK_UPTIME, 0, 0, 0) ^
		rpi4os_call(SYS_GETPID, 0, 0, 0, 0) << 40) * 0xBF58476D1CE4E5B9;

	*block++ = argc;
	for (long i = 0; i < argc; i++) *block++ = (unsigned long)argv[i];
	*block++ = 0;
	*block++ = (unsigned long)(card ? on_card : in_ram);
	for (int i = 0; defaults[i]; i++) *block++ = (unsigned long)defaults[i];
	*block++ = 0;
	const unsigned long aux[] = {
		AT_PHDR, (unsigned long)&__ehdr_start + __ehdr_start.e_phoff,
		AT_PHENT, __ehdr_start.e_phentsize,
		AT_PHNUM, __ehdr_start.e_phnum,
		AT_PAGESZ, 4096,
		AT_RANDOM, (unsigned long)random,
		0, 0
	};
	for (unsigned i = 0; i < sizeof aux / sizeof *aux; i++) *block++ = aux[i];
}
