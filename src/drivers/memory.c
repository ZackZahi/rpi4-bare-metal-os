// memory.c - Physical page allocator and kmalloc/kfree
//
// The bitmap has one bit for every 4KB from address 0 to the end of RAM. It is 1 if
// the page is in use, or isn't ours to hand out: the kernel, programs.tar, and the
// holes where there is no RAM. See memory.h for the layout.

#include "memory.h"
#include "mailbox.h"
#include "tar.h"
#include "uart.h"
#include "smp.h"

#define MB              (1024UL * 1024)
#define GB              (1024 * MB)

// Between this and 4GB there are devices, on every Pi 4
#define DEVICES_START   0xFC000000UL

// What we use if the firmware doesn't tell how much there is
#define RAM_UNKNOWN     (64 * MB)

extern char __stack_top[];      // End of the kernel (linker.ld)

// Protects the bitmap, the heap and the free list
static spinlock_t memory_lock = SPINLOCK_INIT;

// RAM, from low to high addresses
#define MAX_RANGES      3
static memory_range_t ranges[MAX_RANGES];
static int range_count = 0;

static unsigned long *page_bitmap = 0;
#define WORD_BITS       64

static unsigned long first_page = 0;    // The first that isn't the kernel's
static unsigned long end_page = 0;      // Just after the last
static unsigned long total_pages = 0;   // Without the holes
static unsigned long used_pages = 0;

// There is no free page before this one. Without it, each search would go through
// everything that is in use, and that can be GBs.
static unsigned long search_start = 0;

static inline void bitmap_set(unsigned long page) {
    page_bitmap[page / WORD_BITS] |= 1UL << (page % WORD_BITS);
}

static inline void bitmap_clear(unsigned long page) {
    page_bitmap[page / WORD_BITS] &= ~(1UL << (page % WORD_BITS));
}

static inline int bitmap_test(unsigned long page) {
    return (page_bitmap[page / WORD_BITS] >> (page % WORD_BITS)) & 1;
}

// The first page from `page` on that is in use (used = 1) or free (used = 0).
// Returns `end` if there is none before that. Looks at 64 pages at a time.
static unsigned long bitmap_find(unsigned long page, unsigned long end, int used) {
    while (page < end) {
        unsigned long word = page_bitmap[page / WORD_BITS];
        if (!used) word = ~word;
        word >>= page % WORD_BITS;
        if (word) {
            page += __builtin_ctzl(word);
            return page < end ? page : end;
        }
        page += WORD_BITS - page % WORD_BITS;
    }
    return end;
}

typedef struct block_header {
    unsigned long size;
    unsigned long magic;
    struct block_header *next;
    int is_page_alloc;
} block_header_t;

#define BLOCK_MAGIC     0xDEADBEEFUL
#define HEADER_SIZE     sizeof(block_header_t)

#define HEAP_PAGES      64
#define HEAP_SIZE       (HEAP_PAGES * PAGE_SIZE)

static unsigned char *heap_start = 0;
static unsigned char *heap_end = 0;
static unsigned char *heap_brk = 0;
static block_header_t *free_list = 0;

// ---- How much RAM is there? ----

static void add_range(unsigned long start, unsigned long end) {
    if (start >= end) return;
    // See if it is really there: the last page has to remember something
    volatile unsigned long *test = (volatile unsigned long *)(end - PAGE_SIZE);
    unsigned long before = *test;
    *test = 0x5AFE5AFE12345678UL;
    asm volatile("dsb sy");
    int works = *test == 0x5AFE5AFE12345678UL;
    *test = before;
    if (!works) {
        uart_puts("  ERROR: no RAM before ");
        uart_put_hex(end);
        uart_puts("\n");
        return;
    }
    ranges[range_count].start = start;
    ranges[range_count].end = end;
    range_count++;
}

static void find_ram(void) {
    // In the first GB, the graphics processor has a part. The firmware says what is ours.
    unsigned int memory[2] = { 0, 0 };
    unsigned long low_end = 0;
    if (mailbox_ask(MAILBOX_ARM_MEMORY, memory, 2) == 0 && memory[0] == 0)
        low_end = memory[1] & ~(PAGE_SIZE - 1UL);
    if (low_end > GB) low_end = GB;
    if (low_end < RAM_UNKNOWN) {
        uart_puts("  The firmware doesn't tell how much RAM there is\n");
        add_range(0, RAM_UNKNOWN);
        return;
    }
    add_range(0, low_end);

    // It never mentions the rest. But the board's revision number has the total:
    // bits 20-22 are 0 for 256MB, 1 for 512MB and so on. Bit 23 is set if it has them.
    unsigned int revision = 0;
    if (mailbox_ask(MAILBOX_BOARD_REVISION, &revision, 1) != 0 || !(revision & (1u << 23)))
        return;
    unsigned long size = (256 * MB) << ((revision >> 20) & 7);
    if (size > 8 * GB) return;      // No Pi 4 has that
    add_range(GB, size < DEVICES_START ? size : DEVICES_START);
    add_range(4 * GB, size);
}

const memory_range_t *memory_get_range(int index) {
    return index >= 0 && index < range_count ? &ranges[index] : 0;
}

// ---- Page allocator ----

static int is_programs_tar(unsigned long page) {
    return page >= PROGRAMS_TAR_ADDR / PAGE_SIZE &&
           page < (PROGRAMS_TAR_ADDR + PROGRAMS_TAR_MAX) / PAGE_SIZE;
}

// Is this a page that we hand out?
static int is_ours(unsigned long page) {
    if (page < first_page || is_programs_tar(page)) return 0;
    for (int i = 0; i < range_count; i++)
        if (page >= ranges[i].start / PAGE_SIZE && page < ranges[i].end / PAGE_SIZE) return 1;
    return 0;
}

void memory_init(void) {
    find_ram();
    if (range_count == 0) return;
    end_page = ranges[range_count - 1].end / PAGE_SIZE;

    // The bitmap goes after the kernel, and after that is the first page
    unsigned long bitmap = ((unsigned long)__stack_top + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1UL);
    unsigned long words = (end_page + WORD_BITS - 1) / WORD_BITS;
    page_bitmap = (unsigned long *)bitmap;
    first_page = (bitmap + words * sizeof(unsigned long) + PAGE_SIZE - 1) / PAGE_SIZE;

    for (unsigned long i = 0; i < words; i++)
        page_bitmap[i] = ~0UL;
    for (int i = 0; i < range_count; i++)
        for (unsigned long page = ranges[i].start / PAGE_SIZE;
             page < ranges[i].end / PAGE_SIZE; page++)
            if (page >= first_page && !is_programs_tar(page)) {
                bitmap_clear(page);
                total_pages++;
            }

    // Reserve heap pages
    heap_start = (unsigned char *)(first_page * PAGE_SIZE);
    for (unsigned long i = 0; i < HEAP_PAGES; i++) {
        bitmap_set(first_page + i);
        used_pages++;
    }
    heap_end = heap_start + HEAP_SIZE;
    heap_brk = heap_start;
    free_list = 0;
    search_start = first_page + HEAP_PAGES;

    uart_puts("  ");
    uart_put_dec(total_pages * PAGE_SIZE / MB);
    uart_puts(" MB to use\n");
}

void *page_alloc(void) { return page_alloc_n(1); }

// The _locked functions expect the caller to hold memory_lock

static void *page_alloc_n_locked(unsigned int count) {
    if (count == 0) return 0;
    unsigned long page = bitmap_find(search_start, end_page, 0);
    search_start = page;
    while (page + count <= end_page) {
        unsigned long used = bitmap_find(page, page + count, 1);
        if (used == page + count) {
            for (unsigned long i = 0; i < count; i++) bitmap_set(page + i);
            used_pages += count;
            if (page == search_start) search_start += count;
            return (void *)(page * PAGE_SIZE);
        }
        page = bitmap_find(used, end_page, 0);
    }
    return 0;
}

void *page_alloc_n(unsigned int count) {
    unsigned long flags = spin_lock_irqsave(&memory_lock);
    void *p = page_alloc_n_locked(count);
    spin_unlock_irqrestore(&memory_lock, flags);
    return p;
}

void page_free(void *addr) { page_free_n(addr, 1); }

static void page_free_n_locked(void *addr, unsigned int count) {
    unsigned long page = (unsigned long)addr / PAGE_SIZE;
    for (; count > 0; count--, page++) {
        if (!is_ours(page) || !bitmap_test(page)) continue;
        bitmap_clear(page);
        used_pages--;
        if (page < search_start) search_start = page;
    }
}

void page_free_n(void *addr, unsigned int count) {
    unsigned long flags = spin_lock_irqsave(&memory_lock);
    page_free_n_locked(addr, count);
    spin_unlock_irqrestore(&memory_lock, flags);
}

// ---- kmalloc ----

static void *kmalloc_locked(unsigned long size) {
    if (size == 0 || size > total_pages * PAGE_SIZE) return 0;
    size = (size + 15) & ~15UL;
    unsigned long total = size + HEADER_SIZE;

    if (size > PAGE_SIZE / 2) {
        unsigned int pages = (total + PAGE_SIZE - 1) / PAGE_SIZE;
        void *p = page_alloc_n_locked(pages);
        if (!p) return 0;
        block_header_t *hdr = (block_header_t *)p;
        hdr->size = size; hdr->magic = BLOCK_MAGIC; hdr->next = 0; hdr->is_page_alloc = pages;
        return (void *)((unsigned char *)p + HEADER_SIZE);
    }

    block_header_t *prev = 0;
    block_header_t *blk = free_list;
    while (blk) {
        if (blk->size >= size) {
            if (prev) prev->next = blk->next; else free_list = blk->next;
            blk->next = 0; blk->magic = BLOCK_MAGIC;
            return (void *)((unsigned char *)blk + HEADER_SIZE);
        }
        prev = blk; blk = blk->next;
    }

    if (heap_brk + total > heap_end) {
        unsigned int pages = (total + PAGE_SIZE - 1) / PAGE_SIZE;
        void *p = page_alloc_n_locked(pages);
        if (!p) return 0;
        block_header_t *hdr = (block_header_t *)p;
        hdr->size = size; hdr->magic = BLOCK_MAGIC; hdr->next = 0; hdr->is_page_alloc = pages;
        return (void *)((unsigned char *)p + HEADER_SIZE);
    }

    block_header_t *hdr = (block_header_t *)heap_brk;
    heap_brk += total;
    hdr->size = size; hdr->magic = BLOCK_MAGIC; hdr->next = 0; hdr->is_page_alloc = 0;
    return (void *)((unsigned char *)hdr + HEADER_SIZE);
}

void *kmalloc(unsigned long size) {
    unsigned long flags = spin_lock_irqsave(&memory_lock);
    void *p = kmalloc_locked(size);
    spin_unlock_irqrestore(&memory_lock, flags);
    return p;
}

void kfree(void *ptr) {
    if (!ptr) return;
    unsigned long flags = spin_lock_irqsave(&memory_lock);
    block_header_t *hdr = (block_header_t *)((unsigned char *)ptr - HEADER_SIZE);
    int valid = (hdr->magic == BLOCK_MAGIC);
    if (valid) {
        hdr->magic = 0;
        if (hdr->is_page_alloc > 0) {
            page_free_n_locked((void *)hdr, hdr->is_page_alloc);
        } else {
            hdr->next = free_list;
            free_list = hdr;
        }
    }
    spin_unlock_irqrestore(&memory_lock, flags);
    if (!valid) uart_puts("[kfree] bad magic\n");
}

unsigned long memory_get_total_pages(void) { return total_pages; }
unsigned long memory_get_free_pages(void)  { return total_pages - used_pages; }
unsigned long memory_get_used_pages(void)  { return used_pages; }

// ---- Copying ----

void *memcpy(void *to, const void *from, unsigned long size) {
    unsigned char *d = to;
    const unsigned char *s = from;
    // 8 bytes at a time is a lot faster, but only works for aligned addresses
    if ((((unsigned long)d | (unsigned long)s) & 7) == 0)
        for (; size >= 8; size -= 8, d += 8, s += 8)
            *(unsigned long *)d = *(const unsigned long *)s;
    while (size--) *d++ = *s++;
    return to;
}

void *memset(void *p, int value, unsigned long size) {
    unsigned char *d = p;
    unsigned long word = (unsigned char)value * 0x0101010101010101UL;
    if (((unsigned long)d & 7) == 0)
        for (; size >= 8; size -= 8, d += 8)
            *(unsigned long *)d = word;
    while (size--) *d++ = value;
    return p;
}
