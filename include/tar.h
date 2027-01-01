// tar.h - Fills the filesystem at boot from a tar archive
//
// The filesystem is in RAM, so it starts empty. The user programs come from
// programs.tar, which QEMU or the Pi's firmware loads next to the kernel (see
// the Makefile and config.txt).

#ifndef TAR_H
#define TAR_H

// Where it is loaded. Same number in the Makefile and in config.txt. memory.c
// never hands out this memory, so nothing overwrites it.
#define PROGRAMS_TAR_ADDR   0x08000000UL
#define PROGRAMS_TAR_MAX    (32UL * 1024 * 1024)

// `make run` has QEMU put the date in the last 8 bytes of that: seconds since 1970 in the low
// half, and this in the high half. Same numbers in the Makefile.
#define START_DATE_ADDR     (PROGRAMS_TAR_ADDR + PROGRAMS_TAR_MAX - 8)
#define START_DATE_MAGIC    0x54494D45UL    // "TIME"

// Copy the files and directories of an archive into the filesystem. Reads at
// most max bytes. Returns the number of files, 0 if there is no archive.
// newest: set to when the newest of them was changed, in seconds since 1970.
// Needs the scheduler and interrupts, like all of fs.h.
int tar_unpack(const void *archive, unsigned long max, unsigned long *newest);

#endif // TAR_H
