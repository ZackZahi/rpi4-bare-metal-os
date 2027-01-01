// memory.h - Memory allocator
//
// Two-level allocator:
//   1. Page allocator — manages 4KB pages via bitmap
//   2. kmalloc/kfree  — sub-page allocations from a simple block allocator
//
// Memory layout. How much RAM there is depends on the board:
//   0x00000000 - 0x0007FFFF  : Firmware, spin table
//   0x00080000 - __stack_top : Kernel code + data + BSS, core 0's stack
//   then                     : Bitmap, 32KB for each GB of RAM
//   then                     : Heap (256KB), and pages to hand out
//   0x08000000 - 0x09FFFFFF  : programs.tar (tar.h), never handed out
//   ~0x3B400000 - 0x3FFFFFFF : The graphics processor's (the firmware says where it starts)
//   0x40000000 - 0xFBFFFFFF  : More pages, on boards with 2GB or more
//   0xFC000000 - 0xFFFFFFFF  : Devices, no RAM
//   0x100000000+             : More pages, on boards with 8GB

#ifndef MEMORY_H
#define MEMORY_H

#define PAGE_SIZE       4096
#define PAGE_SHIFT      12

// Find out how much RAM there is, and get ready to hand it out.
// Call once after BSS is cleared, before mmu_init()
void memory_init(void);

// RAM that the kernel may use, from start up to end
typedef struct {
    unsigned long start, end;
} memory_range_t;

// Get one of the ranges that memory_init() found, from 0 up. Returns 0 if there
// are no more.
const memory_range_t *memory_get_range(int index);

// Page allocator: allocate/free 4KB-aligned pages
void *page_alloc(void);                  // Returns NULL on failure
void *page_alloc_n(unsigned int count);  // Allocate contiguous pages
void page_free(void *addr);
void page_free_n(void *addr, unsigned int count);

// kmalloc/kfree: general-purpose allocator for small allocations
void *kmalloc(unsigned long size);
void kfree(void *ptr);

// GCC also calls these by itself, for big structs. The areas must not overlap.
void *memcpy(void *to, const void *from, unsigned long size);
void *memset(void *p, int value, unsigned long size);

// Stats
unsigned long memory_get_total_pages(void);
unsigned long memory_get_free_pages(void);
unsigned long memory_get_used_pages(void);

#endif // MEMORY_H
