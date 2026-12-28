// program.h - The user programs that are built into the kernel image
//
// Each one is compiled and linked on its own (see user/ and the Makefile), so
// it can't use anything from the kernel except system calls.

#ifndef PROGRAM_H
#define PROGRAM_H

// Start of every program's image, written by user/user.ld
typedef struct {
    unsigned long entry;        // Address of the first instruction
    unsigned long code_end;     // Up to here: code and constants, read-only
    unsigned long data_end;     // From there to here: variables. Zero if they
                                // are past the end of the image.
} program_header_t;

typedef struct {
    const char *name;
    const program_header_t *image;
    const unsigned char *image_end;
} program_t;

// Table in src/programs.S. The last entry has name 0.
extern const program_t programs[];

#endif // PROGRAM_H
