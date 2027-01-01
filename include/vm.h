// vm.h - Private memory for processes
//
// A process is a task with its own page tables (an "address space"):
//
//   0x0000000000 - 0x7FFFFFFFFF  Kernel: RAM and devices, the same for everyone
//   0x8000000000 - 0xFFFFFFFFFF  Private: different memory in every process
//
// So the same private address leads to different physical memory in each
// process, and a process has no private address for another one's memory.
//
// Processes run in user mode (EL0), and the kernel's pages are marked as off
// limits for it. A process that uses one is stopped. While the kernel handles a
// system call, it can reach both parts.

#ifndef VM_H
#define VM_H

#define PROCESS_BASE    0x8000000000UL      // 512GB: entry 1 of the L0 table
#define PROCESS_END     0x10000000000UL

// A process's stack is at the very end. The address below it is unused, so a stack that
// grows too big causes a fault. A program's file can ask for a size (see elf.c).
#define USER_STACK_PAGES        16          // 64KB, if it doesn't
#define USER_STACK_PAGES_MAX    16384       // 64MB

// The program and its heap are below this address. Above it, up to the stack, is what
// vm_map() gives out.
#define MAPS_BASE       (PROCESS_BASE + 0x4000000000UL)

typedef struct vm_space {
    unsigned long *l0;      // Top-level page table
    unsigned int asid;      // Tags this space's entries in the TLB
    unsigned int pages;     // Private pages, not counting page tables
    unsigned long heap;     // Where its heap starts, or 0 before elf_load()
    unsigned long heap_pages;
    unsigned long stack;        // Where its stack starts (the lowest address)
    unsigned long next_map;     // Where vm_map() looks first
    int in_use;
    struct vm_space *next;  // For task.c, when it waits to be freed
} vm_space_t;

// In all of these, space 0 means the kernel's own page tables.

// New address space with no private memory. Returns 0 on failure.
vm_space_t *vm_create(void);

// Free an address space and all its private memory. No core may be using it.
void vm_destroy(vm_space_t *space);

typedef enum {
    VM_DATA,    // The process can read and write it, but not run it
    VM_CODE,    // The process can read and run it, but not write it
    VM_CONST    // The process can only read it
} vm_kind_t;

// Give a space zeroed private memory at a page-aligned address. Returns 0, or
// -1 if the address is wrong, already in use, or memory ran out (pages added
// before that stay until vm_destroy). Only the process itself may call this
// for its own space, or whoever created it, before it starts.
int vm_alloc(vm_space_t *space, unsigned long addr, unsigned int pages, vm_kind_t kind);

// Make the current process's heap this many pages big. The heap starts just after the
// program and can grow until MAPS_BASE. New memory is zeroed, and what is cut off
// is free for others at once. Returns 0, or ERR_NO_MEMORY. Then
// the heap has the size it had. The process can be killed while this is busy.
int vm_resize_heap(vm_space_t *space, unsigned long pages);

// Give the current process new zeroed memory, at an address that vm_map() chooses. Returns
// that, or 0 if there is not enough memory. The process can be killed while this is busy.
unsigned long vm_map(vm_space_t *space, unsigned long pages);

// Give back pages from vm_map(), all or a part. Pages that aren't there are skipped. Returns
// 0, or ERR_ADDRESS if these can't be from vm_map().
int vm_unmap(vm_space_t *space, unsigned long addr, unsigned long pages);

// Call after writing instructions to VM_CODE pages (with vm_copy), before the
// process starts. Cores keep instructions in a cache of their own, which
// doesn't notice writes.
void vm_code_written(vm_space_t *space, unsigned long addr, unsigned int pages);

// Use this address space on the calling core
void vm_switch(vm_space_t *space);

// The address where the kernel, from any process, finds the memory that a
// space has at addr. Only good up to the end of the page. 0 if there is none.
void *vm_kernel_address(vm_space_t *space, const void *addr);

// Copy between address spaces
void vm_copy(vm_space_t *dst_space, void *dst,
             vm_space_t *src_space, const void *src, unsigned long size);

// For system calls: copy from an address that the current process gave us.
// Returns 0, or ERR_ADDRESS if any of it isn't the process's own memory (then only part
// may have been copied).
int vm_copy_from_user(void *dst, unsigned long user_src, unsigned long size);

// The other way. Also refuses memory that the process itself can't write to.
int vm_copy_to_user(unsigned long user_dst, const void *src, unsigned long size);

// Read from every page of a buffer, so that a bad address faults here and not
// later, when the caller holds a spinlock
void vm_touch(const void *addr, unsigned long size);

#endif // VM_H
