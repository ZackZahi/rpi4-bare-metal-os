// elf.c - ELF program loader (see elf.h)
//
// Only programs that need nothing else to run: linked at a fixed address, for
// 64-bit ARM, without shared libraries.
//
// The file isn't trusted. Every offset and size in it is checked before use, by
// subtracting from a known limit: adding two numbers from the file could go past
// 2^64, come out small, and pass the check.

#include "elf.h"
#include "memory.h"
#include "syscall.h"

// Layout from the ELF specification. e_ is the file header, p_ a segment.
typedef struct {
    unsigned char  e_ident[16];     // 0x7F "ELF", then class, byte order, version
    unsigned short e_type;
    unsigned short e_machine;
    unsigned int   e_version;
    unsigned long  e_entry;         // Address of the first instruction
    unsigned long  e_phoff;         // Where the segment list is in the file
    unsigned long  e_shoff;
    unsigned int   e_flags;
    unsigned short e_ehsize;
    unsigned short e_phentsize;     // Size of one entry of the list
    unsigned short e_phnum;         // Number of entries
    unsigned short e_shentsize;
    unsigned short e_shnum;
    unsigned short e_shstrndx;
} elf_header_t;

typedef struct {
    unsigned int  p_type;
    unsigned int  p_flags;
    unsigned long p_offset;         // Where its content is in the file
    unsigned long p_vaddr;          // Where it goes in memory
    unsigned long p_paddr;
    unsigned long p_filesz;         // Bytes in the file
    unsigned long p_memsz;          // Bytes in memory. The extra ones are zero.
    unsigned long p_align;
} elf_segment_t;

#define ELFCLASS64      2
#define ELFDATA2LSB     1       // Little-endian
#define ET_EXEC         2       // Program linked at a fixed address
#define EM_AARCH64      183
#define PT_LOAD         1       // Goes in memory
#define PT_INTERP       3       // Names the loader of shared libraries it needs
#define PT_GNU_STACK    0x6474E551  // Its size in memory is how big the stack should be, or 0.
                                    // `ld -z stack-size=` sets that.
#define PF_X            1
#define PF_W            2

// Segments must end before this
#define SEGMENTS_END    (MAPS_BASE - PAGE_SIZE)

static const char no_memory[] = "not enough memory";

static void copy_bytes(void *dst, const unsigned char *src, unsigned long size) {
    unsigned char *d = dst;
    while (size--) *d++ = *src++;
}

static const char *check_header(const elf_header_t *h, unsigned long size) {
    if (h->e_ident[0] != 0x7F || h->e_ident[1] != 'E' ||
        h->e_ident[2] != 'L' || h->e_ident[3] != 'F')
        return "not an ELF program";
    if (h->e_ident[4] != ELFCLASS64 || h->e_ident[5] != ELFDATA2LSB ||
        h->e_machine != EM_AARCH64)
        return "made for another kind of processor";
    if (h->e_type != ET_EXEC)
        return "not a program linked at a fixed address";
    if (h->e_phentsize != sizeof(elf_segment_t) || h->e_phoff > size ||
        h->e_phnum > (size - h->e_phoff) / sizeof(elf_segment_t))
        return "broken segment list";
    return 0;
}

// Load one segment. next_free: the first page after the previous segment.
static const char *load_segment(vm_space_t *space, const unsigned char *file,
                                unsigned long size, const elf_segment_t *s,
                                unsigned long *next_free) {
    if (s->p_offset > size || s->p_filesz > size - s->p_offset ||
        s->p_filesz > s->p_memsz)
        return "segment goes past the end of the file";
    if (s->p_vaddr < PROCESS_BASE || s->p_vaddr > SEGMENTS_END ||
        s->p_memsz > SEGMENTS_END - s->p_vaddr)
        return "segment outside the memory for programs";
    if ((s->p_flags & PF_W) && (s->p_flags & PF_X))
        return "segment is both writable and executable";

    // Permissions are per page, so two segments can't share one
    unsigned long start = s->p_vaddr & ~(PAGE_SIZE - 1UL);
    unsigned long end = (s->p_vaddr + s->p_memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1UL);
    if (start < *next_free)
        return "segments overlap, share a page or are out of order";
    *next_free = end;

    // Checked first, or a file that asks for 500GB would use up all memory
    // before vm_alloc() finds out
    unsigned long pages = (end - start) / PAGE_SIZE;
    vm_kind_t kind = (s->p_flags & PF_X) ? VM_CODE :
                     (s->p_flags & PF_W) ? VM_DATA : VM_CONST;
    if (pages > memory_get_free_pages() || vm_alloc(space, start, pages, kind) != 0)
        return no_memory;

    // The new pages are zeroed, so what isn't in the file is already right
    vm_copy(space, (void *)s->p_vaddr, 0, file + s->p_offset, s->p_filesz);
    if (kind == VM_CODE)
        vm_code_written(space, start, pages);
    return 0;
}

static const char *load(vm_space_t *space, const void *file, unsigned long size,
                        unsigned long *entry) {
    const unsigned char *bytes = file;
    elf_header_t header;
    if (size < sizeof(header))
        return "not an ELF program";
    copy_bytes(&header, bytes, sizeof(header));
    const char *error = check_header(&header, size);
    if (error) return error;

    unsigned long next_free = PROCESS_BASE;
    unsigned long stack_pages = USER_STACK_PAGES;
    int entry_ok = 0;
    for (unsigned int i = 0; i < header.e_phnum; i++) {
        // Copied, because the list doesn't have to be aligned in the file
        elf_segment_t s;
        copy_bytes(&s, bytes + header.e_phoff + i * sizeof(s), sizeof(s));

        if (s.p_type == PT_INTERP)
            return "needs shared libraries";
        if (s.p_type == PT_GNU_STACK && s.p_memsz != 0) {
            if (s.p_memsz > USER_STACK_PAGES_MAX * (unsigned long)PAGE_SIZE)
                return "wants a stack that is too big";
            stack_pages = (s.p_memsz + PAGE_SIZE - 1) / PAGE_SIZE;
            if (stack_pages < USER_STACK_PAGES) stack_pages = USER_STACK_PAGES;
        }
        if (s.p_type != PT_LOAD || s.p_memsz == 0)
            continue;               // Notes for debuggers and such
        error = load_segment(space, bytes, size, &s, &next_free);
        if (error) return error;

        if ((s.p_flags & PF_X) && header.e_entry >= s.p_vaddr &&
            header.e_entry - s.p_vaddr < s.p_memsz)
            entry_ok = 1;
    }
    if (!entry_ok || (header.e_entry & 3))
        return "doesn't start in its own code";

    // The page between them stays empty, so a loop that runs past the end of an array
    // is noticed there, and doesn't change the heap
    space->heap = next_free + PAGE_SIZE;

    space->stack = PROCESS_END - stack_pages * PAGE_SIZE;
    if (stack_pages > memory_get_free_pages() ||
        vm_alloc(space, space->stack, stack_pages, VM_DATA) != 0)
        return no_memory;
    *entry = header.e_entry;
    return 0;
}

int elf_load(vm_space_t *space, const void *file, unsigned long size, unsigned long *entry,
             const char **error) {
    *error = load(space, file, size, entry);
    return !*error ? 0 : *error == no_memory ? ERR_NO_MEMORY : ERR_NOT_PROGRAM;
}
