// vm.c - Private memory for processes (see vm.h for the layout)
//
// Every address space has its own L0 table. Entry 0 points to the kernel's L1
// table, which all of them share, and entry 1 to private tables:
//
//   L0[0] → kernel L1 → kernel L2 (2MB blocks)
//   L0[1] → own L1    → own L2    → own L3 → private 4KB pages
//
// The TLB remembers translations. Private ones are tagged with the space's
// number (ASID), so switching process doesn't need a TLB flush. Kernel ones
// are global: valid in every space.

#include "vm.h"
#include "mmu.h"
#include "memory.h"
#include "smp.h"
#include "task.h"

// A dead process's space is freed just after its task slot, by the core that
// ran it, so there can be a few more spaces than tasks
#define MAX_SPACES      (MAX_TASKS + NUM_CORES)

static vm_space_t spaces[MAX_SPACES];
static spinlock_t spaces_lock = SPINLOCK_INIT;  // Protects in_use

// Private pages. The kernel never runs what is in them (PXN), whatever the kind.
#define PAGE_PRIVATE    (PT_VALID | PT_PAGE | PT_AF | PT_ATTR(MT_NORMAL) | PT_ISH | \
                         PT_NG | PT_PXN)
#define PAGE_DATA       (PAGE_PRIVATE | PT_AP_RW_ALL | PT_UXN)
#define PAGE_CODE       (PAGE_PRIVATE | PT_AP_RO_ALL)
#define PAGE_CONST      (PAGE_PRIVATE | PT_AP_RO_ALL | PT_UXN)

// A process can't make its heap so big that less than this is free (4MB). Or the kernel
// couldn't start a program or open a file any more.
#define KEEP_FREE       1024

static void *alloc_zeroed_page(void) {
    unsigned long *page = page_alloc();
    if (page)
        for (int i = 0; i < 512; i++)
            page[i] = 0;
    return page;
}

// Kernel memory is identity-mapped, so a table's physical address is also
// where we can read it
static unsigned long *entry_target(unsigned long entry) {
    return (unsigned long *)(entry & PT_ADDR_MASK);
}

// Find the L3 entry for a private address. create: add missing tables.
static unsigned long *find_entry(vm_space_t *space, unsigned long addr, int create) {
    unsigned long *table = space->l0;
    for (int shift = 39; shift > 12; shift -= 9) {
        unsigned long *entry = &table[(addr >> shift) & 511];
        if (!(*entry & PT_VALID)) {
            void *page = create ? alloc_zeroed_page() : 0;
            if (!page) return 0;
            // The MMU must not see the new table before its zeroes
            asm volatile("dsb ishst" ::: "memory");
            *entry = (unsigned long)page | TABLE_ENTRY;
        }
        table = entry_target(*entry);
    }
    return &table[(addr >> 12) & 511];
}

vm_space_t *vm_create(void) {
    vm_space_t *space = 0;
    unsigned long flags = spin_lock_irqsave(&spaces_lock);
    for (int i = 0; i < MAX_SPACES; i++) {
        if (!spaces[i].in_use) {
            space = &spaces[i];
            space->in_use = 1;
            space->asid = i + 1;    // 0 is the kernel's own
            break;
        }
    }
    spin_unlock_irqrestore(&spaces_lock, flags);
    if (!space) return 0;

    space->pages = 0;
    space->heap = 0;
    space->heap_pages = 0;
    space->stack = PROCESS_END;
    space->next_map = MAPS_BASE;
    space->l0 = alloc_zeroed_page();
    if (!space->l0) {
        space->in_use = 0;
        return 0;
    }
    space->l0[0] = mmu_kernel_l0()[0];
    asm volatile("dsb ishst" ::: "memory");
    return space;
}

// Free a table and everything below it. Level 3 entries are data pages.
static void free_table(unsigned long *table, int level) {
    for (int i = 0; i < 512; i++) {
        if (!(table[i] & PT_VALID)) continue;
        if (level < 3)
            free_table(entry_target(table[i]), level + 1);
        else
            page_free(entry_target(table[i]));
    }
    page_free(table);
}

// Every core must forget a space's translations before its pages, or its ASID, go to
// someone else
static void forget_translations(vm_space_t *space) {
    asm volatile("dsb ishst\n"
                 "tlbi aside1is, %0\n"
                 "dsb ish\n"
                 "isb" :: "r"((unsigned long)space->asid << 48) : "memory");
}

void vm_destroy(vm_space_t *space) {
    forget_translations(space);

    // Not entry 0: that is the kernel's
    if (space->l0[1] & PT_VALID)
        free_table(entry_target(space->l0[1]), 1);
    page_free(space->l0);

    unsigned long flags = spin_lock_irqsave(&spaces_lock);
    space->in_use = 0;
    spin_unlock_irqrestore(&spaces_lock, flags);
}

int vm_alloc(vm_space_t *space, unsigned long addr, unsigned int pages, vm_kind_t kind) {
    if (!space || (addr & (PAGE_SIZE - 1)) || addr < PROCESS_BASE ||
        addr >= PROCESS_END || pages > (PROCESS_END - addr) / PAGE_SIZE)
        return -1;

    unsigned long flags = kind == VM_CODE  ? PAGE_CODE :
                          kind == VM_CONST ? PAGE_CONST : PAGE_DATA;
    int result = 0;
    for (; pages > 0 && result == 0; pages--, addr += PAGE_SIZE) {
        // If the process is killed, that has to wait until its tables have the page.
        // Otherwise nobody would free it.
        unsigned long irq = irq_save();
        unsigned long *entry = find_entry(space, addr, 1);
        void *page = (entry && !(*entry & PT_VALID)) ? alloc_zeroed_page() : 0;
        if (page) {
            asm volatile("dsb ishst" ::: "memory");
            *entry = (unsigned long)page | flags;
            space->pages++;
        } else {
            result = -1;
        }
        irq_restore(irq);
    }
    asm volatile("dsb ishst\n"
                 "isb" ::: "memory");
    return result;
}

static void shrink_heap(vm_space_t *space, unsigned long pages) {
    while (space->heap_pages > pages) {
        // A few at a time, because interrupts are off, for the same reason as in
        // vm_alloc()
        void *unused[64];
        int count = 0;
        unsigned long irq = irq_save();
        while (space->heap_pages > pages && count < 64) {
            space->heap_pages--;
            unsigned long *entry = find_entry(space, space->heap + space->heap_pages * PAGE_SIZE, 0);
            unused[count++] = entry_target(*entry);
            *entry = 0;
            space->pages--;
        }
        forget_translations(space);
        while (count > 0) page_free(unused[--count]);
        irq_restore(irq);
    }
}

int vm_resize_heap(vm_space_t *space, unsigned long pages) {
    unsigned long end = MAPS_BASE - PAGE_SIZE;
    unsigned long old = space->heap_pages;
    if (pages <= old) {
        shrink_heap(space, pages);
        return 0;
    }
    if (space->heap > end || pages > (end - space->heap) / PAGE_SIZE ||
        pages - old + KEEP_FREE > memory_get_free_pages())
        return ERR_NO_MEMORY;

    while (space->heap_pages < pages) {
        // Look again each time: others take memory too, and so do the page tables
        if (memory_get_free_pages() <= KEEP_FREE ||
            vm_alloc(space, space->heap + space->heap_pages * PAGE_SIZE, 1, VM_DATA) != 0) {
            shrink_heap(space, old);
            return ERR_NO_MEMORY;
        }
        space->heap_pages++;
    }
    return 0;
}

// ---- Memory outside the heap ----

#define TABLE_BYTES (512UL * PAGE_SIZE)         // What one L3 table is for

// Find unused addresses for this many bytes, between start and end. Returns 0 if there
// are none.
static unsigned long find_gap(vm_space_t *space, unsigned long size, unsigned long start,
                              unsigned long end) {
    unsigned long addr = start;
    while (start < end && size <= end - start) {
        if (addr >= start + size) return start;
        unsigned long *entry = find_entry(space, addr, 0);
        if (!entry) {
            addr = (addr & ~(TABLE_BYTES - 1)) + TABLE_BYTES;   // Nothing in this whole table
        } else {
            addr += PAGE_SIZE;
            if (*entry & PT_VALID) start = addr;
        }
    }
    return 0;
}

unsigned long vm_map(vm_space_t *space, unsigned long pages) {
    // The pages before and after it stay empty, so a loop that runs past the end is noticed
    unsigned long end = space->stack - PAGE_SIZE;
    if (pages == 0 || pages > (end - MAPS_BASE) / PAGE_SIZE - 2 ||
        pages + KEEP_FREE > memory_get_free_pages())
        return 0;
    unsigned long size = (pages + 2) * PAGE_SIZE;
    // Go on after the last one. There are so many addresses that this rarely gets to the end.
    unsigned long gap = find_gap(space, size, space->next_map, end);
    if (!gap) gap = find_gap(space, size, MAPS_BASE, end);
    if (!gap) return 0;
    unsigned long addr = gap + PAGE_SIZE;
    space->next_map = addr + pages * PAGE_SIZE;

    for (unsigned long done = 0; done < pages; done++) {
        if (memory_get_free_pages() <= KEEP_FREE ||
            vm_alloc(space, addr + done * PAGE_SIZE, 1, VM_DATA) != 0) {
            vm_unmap(space, addr, done);
            return 0;
        }
    }
    return addr;
}

// If an L3 table is empty now, free it too. Or a program that often gets and returns memory
// would leave more and more of them.
static void free_empty_table(vm_space_t *space, unsigned long addr) {
    unsigned long irq = irq_save();
    unsigned long *first = find_entry(space, addr & ~(TABLE_BYTES - 1), 0);
    int used = !first;
    for (int i = 0; i < 512 && !used; i++) used = (first[i] & PT_VALID) != 0;
    if (!used) {
        unsigned long *l1 = entry_target(space->l0[addr >> 39 & 511]);
        unsigned long *l2 = entry_target(l1[addr >> 30 & 511]);
        l2[addr >> 21 & 511] = 0;
        forget_translations(space);
        page_free(first);
    }
    irq_restore(irq);
}

int vm_unmap(vm_space_t *space, unsigned long addr, unsigned long pages) {
    if ((addr & (PAGE_SIZE - 1)) || addr < MAPS_BASE || addr >= space->stack ||
        pages > (space->stack - addr) / PAGE_SIZE)
        return ERR_ADDRESS;

    unsigned long end = addr + pages * PAGE_SIZE;
    while (addr < end) {
        unsigned long table_end = (addr & ~(TABLE_BYTES - 1)) + TABLE_BYTES;
        unsigned long stop = end < table_end ? end : table_end;
        unsigned long in_table = addr;
        int found = 0;
        while (addr < stop) {
            // A few at a time with interrupts off, as in shrink_heap()
            void *unused[64];
            int count = 0;
            unsigned long irq = irq_save();
            unsigned long *entry = find_entry(space, addr, 0);
            if (!entry) addr = stop;
            for (; addr < stop && count < 64; addr += PAGE_SIZE, entry++) {
                if (!(*entry & PT_VALID)) continue;
                unused[count++] = entry_target(*entry);
                *entry = 0;
                space->pages--;
            }
            if (count > 0) forget_translations(space);
            found |= count;
            while (count > 0) page_free(unused[--count]);
            irq_restore(irq);
        }
        if (found) free_empty_table(space, in_table);
    }
    return 0;
}

void vm_code_written(vm_space_t *space, unsigned long addr, unsigned int pages) {
    // Write it from the data cache to RAM, where instructions are fetched from
    for (; pages > 0; pages--, addr += PAGE_SIZE) {
        void *page = vm_kernel_address(space, (void *)addr);
        if (page) cache_clean_range(page, PAGE_SIZE);
    }
    // Then empty the instruction cache of every core
    asm volatile("ic ialluis\n"
                 "dsb ish\n"
                 "isb" ::: "memory");
}

void vm_switch(vm_space_t *space) {
    unsigned long ttbr = (unsigned long)mmu_kernel_l0();
    if (space)
        ttbr = (unsigned long)space->l0 | ((unsigned long)space->asid << 48);

    unsigned long current;
    asm volatile("mrs %0, ttbr0_el1" : "=r"(current));
    if (current == ttbr) return;
    asm volatile("msr ttbr0_el1, %0\n"
                 "isb" :: "r"(ttbr) : "memory");
}

void *vm_kernel_address(vm_space_t *space, const void *addr) {
    unsigned long a = (unsigned long)addr;
    if (a < PROCESS_BASE) return (void *)a;     // Already a kernel address
    if (!space || a >= PROCESS_END) return 0;

    unsigned long *entry = find_entry(space, a, 0);
    if (!entry || !(*entry & PT_VALID)) return 0;
    return (unsigned char *)entry_target(*entry) + (a & (PAGE_SIZE - 1));
}

void vm_copy(vm_space_t *dst_space, void *dst,
             vm_space_t *src_space, const void *src, unsigned long size) {
    unsigned char *d = dst;
    const unsigned char *s = src;

    // Neighboring private pages can be far apart in RAM, so go page by page
    while (size > 0) {
        unsigned char *to = vm_kernel_address(dst_space, d);
        const unsigned char *from = vm_kernel_address(src_space, s);
        if (!to || !from) return;

        unsigned long chunk = PAGE_SIZE - ((unsigned long)d & (PAGE_SIZE - 1));
        unsigned long src_left = PAGE_SIZE - ((unsigned long)s & (PAGE_SIZE - 1));
        if (chunk > src_left) chunk = src_left;
        if (chunk > size) chunk = size;

        // 8 bytes at a time is a lot faster, but only works for aligned addresses
        unsigned long i = 0;
        if ((((unsigned long)to | (unsigned long)from) & 7) == 0)
            for (; i + 8 <= chunk; i += 8)
                *(unsigned long *)(to + i) = *(const unsigned long *)(from + i);
        for (; i < chunk; i++)
            to[i] = from[i];
        d += chunk;
        s += chunk;
        size -= chunk;
    }
}

// Copy between kernel memory and an address that the current process gave us
static int copy_user(unsigned long user, unsigned char *kernel, unsigned long size, int to_user) {
    vm_space_t *space = get_current_task()->space;
    if (!space || user < PROCESS_BASE || user >= PROCESS_END ||
        size > PROCESS_END - user)
        return ERR_ADDRESS;

    // Looking up each page ourselves means a missing one is an error here, not
    // a fault in the kernel. The pages can't go away while we copy: only the
    // process itself could change them, and it is waiting for us.
    while (size > 0) {
        unsigned long *entry = find_entry(space, user, 0);
        if (!entry || !(*entry & PT_VALID)) return ERR_ADDRESS;
        // The kernel uses its own mapping of the page, which is always
        // writable, so the hardware wouldn't stop us
        if (to_user && (*entry & PT_AP_MASK) != PT_AP_RW_ALL) return ERR_ADDRESS;

        unsigned long offset = user & (PAGE_SIZE - 1);
        unsigned char *page = (unsigned char *)entry_target(*entry) + offset;
        unsigned long chunk = PAGE_SIZE - offset;
        if (chunk > size) chunk = size;
        if (to_user)
            vm_copy(0, page, 0, kernel, chunk);
        else
            vm_copy(0, kernel, 0, page, chunk);
        kernel += chunk;
        user += chunk;
        size -= chunk;
    }
    return 0;
}

int vm_copy_from_user(void *dst, unsigned long user_src, unsigned long size) {
    return copy_user(user_src, dst, size, 0);
}

int vm_copy_to_user(unsigned long user_dst, const void *src, unsigned long size) {
    return copy_user(user_dst, (unsigned char *)src, size, 1);
}

void vm_touch(const void *addr, unsigned long size) {
    unsigned long p = (unsigned long)addr;
    unsigned long end = p + size;
    while (p < end) {
        (void)*(const volatile unsigned char *)p;
        p = (p & ~(PAGE_SIZE - 1UL)) + PAGE_SIZE;
    }
}
