// tar.h - Fills the filesystem at boot from a tar archive
//
// The filesystem is in RAM, so it starts empty. The user programs come from
// programs.tar, which QEMU or the Pi's firmware loads next to the kernel (see
// the Makefile and config.txt).

#ifndef TAR_H
#define TAR_H

// Where it is loaded. Same number in the Makefile and in config.txt. It is above
// the 64MB that memory.c hands out, so nothing overwrites it.
#define PROGRAMS_TAR_ADDR   0x08000000UL
#define PROGRAMS_TAR_MAX    (16UL * 1024 * 1024)

// Copy the files and directories of an archive into the filesystem. Reads at
// most max bytes. Returns the number of files, 0 if there is no archive.
// Needs the scheduler and interrupts, like all of fs.h.
int tar_unpack(const void *archive, unsigned long max);

#endif // TAR_H
