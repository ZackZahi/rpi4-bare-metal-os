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
// Processes still run in kernel mode (EL1), so nothing stops one from using a
// kernel address on purpose. The kernel's pages are already marked as off
// limits for user mode (EL0), which will enforce it.

#ifndef VM_H
#define VM_H

#define PROCESS_BASE    0x8000000000UL      // 512GB: entry 1 of the L0 table
#define PROCESS_END     0x10000000000UL

typedef struct vm_space {
    unsigned long *l0;      // Top-level page table
    unsigned int asid;      // Tags this space's entries in the TLB
    unsigned int pages;     // Private pages, not counting page tables
    int in_use;
} vm_space_t;

// In all of these, space 0 means the kernel's own page tables.

// New address space with no private memory. Returns 0 on failure.
vm_space_t *vm_create(void);

// Free an address space and all its private memory. No core may be using it.
void vm_destroy(vm_space_t *space);

// Give a space zeroed private memory at a page-aligned address. Returns 0, or
// -1 if the address is wrong, already in use, or memory ran out (pages added
// before that stay until vm_destroy). Only the process itself may call this
// for its own space, or whoever created it, before it starts.
int vm_alloc(vm_space_t *space, unsigned long addr, unsigned int pages);

// Use this address space on the calling core
void vm_switch(vm_space_t *space);

// The address where the kernel, from any process, finds the memory that a
// space has at addr. Only good up to the end of the page. 0 if there is none.
void *vm_kernel_address(vm_space_t *space, const void *addr);

// Copy between address spaces
void vm_copy(vm_space_t *dst_space, void *dst,
             vm_space_t *src_space, const void *src, unsigned long size);

// Read from every page of a buffer, so that a bad address faults here and not
// later, when the caller holds a spinlock
void vm_touch(const void *addr, unsigned long size);

#endif // VM_H
