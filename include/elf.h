// elf.h - Loads ELF files, the format in which the linker writes programs
//
// An ELF file starts with a header, which says where the program starts and
// where to find the list of segments. A segment is a piece of the file with the
// address where it goes in memory, and whether it is code, constants or
// variables.

#ifndef ELF_H
#define ELF_H

#include "vm.h"

// Put a program in an address space that has no private memory yet.
// file, size: the whole ELF file, in kernel memory. It can contain anything: a
//   broken file gives an error.
// entry: set to the address of the program's first instruction. This also decides where
//   the space's heap starts, and makes its stack.
// Returns 0, ERR_NO_MEMORY, or ERR_NOT_PROGRAM, and then *error says what is wrong. Part
// of the program may already be in the space, so the caller has to destroy it.
int elf_load(vm_space_t *space, const void *file, unsigned long size, unsigned long *entry,
             const char **error);

#endif // ELF_H
