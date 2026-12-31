// malloc.c - Memory of any size for programs
//
// The kernel gives a program one piece of memory, the heap, and can only make it longer
// or shorter at its end (resize_heap()). This divides it into blocks:
//
//   | header, memory | header, memory | header, memory | ... | end marker |
//
// A header has the size of its own block, and of the one before it. So from any block
// we can find both of its neighbors. When a block is freed, it is joined with a neighbor
// that is free too. So there are never two free blocks next to each other.
//
// Free blocks are in lists by size. They keep the links in the memory that nobody uses.

#include "user.h"

typedef struct block {
    unsigned long before;       // Size of the block before this one. 0: this is the first.
    unsigned long size;         // With the header. A multiple of 16, plus USED.
    // From here on it is the program's memory. Only a free block has these:
    struct block *next;         // In the list
    struct block *previous;     // 0: it is the first in the list
} block_t;

#define USED            1UL
#define HEADER_SIZE     16UL
#define MIN_BLOCK       sizeof(block_t)

#define MAX_SIZE        (1UL << 40)     // More than a process can have
#define GROW            (64 * 1024UL)   // Get at least this much from the kernel, and
#define GIVE_BACK       (1024 * 1024UL) // give memory back if this much is free at the end

// The end marker is a header without memory. It counts as used, so nothing is joined
// with it.
static char *heap;
static unsigned long heap_size;         // 0 before the first malloc()

static unsigned long size_of(const block_t *block) { return block->size & ~USED; }
static int is_free(const block_t *block)           { return !(block->size & USED); }
static void *memory_of(block_t *block)             { return (char *)block + HEADER_SIZE; }

static block_t *block_at(block_t *block, long distance) {
    return (block_t *)((char *)block + distance);
}
static block_t *block_after(block_t *block) { return block_at(block, size_of(block)); }
static block_t *end_marker(void) { return (block_t *)(heap + heap_size - HEADER_SIZE); }

// ---- Lists of free blocks ----

// Below 1024 bytes, there is a list for each size. Above that, one for the sizes from
// 1024 to 2047, one from 2048 to 4095, and so on.
#define SMALL_LISTS 64
static block_t *lists[SMALL_LISTS + 32];
#define LIST_COUNT (int)(sizeof(lists) / sizeof(lists[0]))

static int list_for(unsigned long size) {
    if (size < SMALL_LISTS * 16) return size / 16;
    return SMALL_LISTS + (63 - __builtin_clzl(size)) - 10;
}

static void add_to_list(block_t *block) {
    block_t **list = &lists[list_for(size_of(block))];
    block->previous = 0;
    block->next = *list;
    if (*list) (*list)->previous = block;
    *list = block;
}

static void take_from_list(block_t *block) {
    if (block->previous) block->previous->next = block->next;
    else                 lists[list_for(size_of(block))] = block->next;
    if (block->next) block->next->previous = block->previous;
}

// Find a free block with at least this size. In its own list, some blocks can be too
// small. Look at no more than `tries` of those. Any block in the later lists fits.
static block_t *find_free(unsigned long size, unsigned long tries) {
    int list = list_for(size);
    for (block_t *block = lists[list]; block && tries > 0; block = block->next, tries--)
        if (block->size >= size) return block;
    while (++list < LIST_COUNT)
        if (lists[list]) return lists[list];
    return 0;
}

// ---- Blocks ----

// Give a block another size, and tell the next one
static void set_size(block_t *block, unsigned long size, unsigned long used) {
    block->size = size | used;
    block_after(block)->before = size;
}

// Make a used block free, and join it with its neighbors. Returns the whole free block.
static block_t *release(block_t *block) {
    unsigned long size = size_of(block);
    block_t *after = block_after(block);
    if (is_free(after)) {
        take_from_list(after);
        size += size_of(after);
    }
    block_t *before = block_at(block, -(long)block->before);
    if (block->before && is_free(before)) {
        take_from_list(before);
        size += size_of(before);
        block->size = 0;        // No header any more, so free() notices if it comes again
        block = before;
    }
    set_size(block, size, 0);
    add_to_list(block);
    return block;
}

// If a used block is much bigger than needed, make the rest free. Returns that, or 0.
static block_t *cut(block_t *block, unsigned long size) {
    unsigned long rest = size_of(block) - size;
    if (rest < MIN_BLOCK) return 0;
    block_t *second = block_at(block, size);
    set_size(block, size, USED);
    set_size(second, rest, USED);
    return release(second);
}

// ---- The heap ----

// Get memory from the kernel, so that the last block is free and has at least this size
static int grow(unsigned long size) {
    unsigned long needed = size;
    if (heap_size == 0) {
        needed += HEADER_SIZE;                  // For the end marker
    } else {
        block_t *last = block_at(end_marker(), -(long)end_marker()->before);
        if (is_free(last)) {
            if (last->size >= size) return 1;
            needed -= last->size;
        }
    }
    unsigned long page = 4096;
    needed = (needed + page - 1) & ~(page - 1);
    unsigned long more = needed > GROW ? needed : GROW;
    char *start = resize_heap(heap_size + more);
    if (!start) {
        more = needed;
        start = resize_heap(heap_size + more);
        if (!start) return 0;
    }

    // The old end marker becomes the header of a block with the new memory
    block_t *block = (block_t *)(heap_size ? heap + heap_size - HEADER_SIZE : start);
    heap = start;
    heap_size += more;
    end_marker()->size = USED;
    set_size(block, (char *)end_marker() - (char *)block, USED);
    release(block);
    return 1;
}

// Give memory at the end of the heap back to the kernel, if this free block is there and
// is big. Keep some, for a program that soon wants more.
static void shrink(block_t *block) {
    if (block_after(block) != end_marker() || block->size < GIVE_BACK) return;
    take_from_list(block);
    unsigned long keep = (char *)block - heap + GROW;
    heap_size = (keep + 4095) & ~4095UL;
    resize_heap(heap_size);
    end_marker()->size = USED;
    set_size(block, (char *)end_marker() - (char *)block, 0);
    add_to_list(block);
}

// ---- What programs use ----

// The size of a block for this much memory. 0 if that is impossible.
static unsigned long block_size(unsigned long size) {
    if (size > MAX_SIZE) return 0;
    size = (size + HEADER_SIZE + 15) & ~15UL;
    return size < MIN_BLOCK ? MIN_BLOCK : size;
}

// Find the block of an address that the program gives us
static block_t *check(void *p, const char *function) {
    block_t *block = (block_t *)((char *)p - HEADER_SIZE);
    unsigned long at = (char *)block - heap;            // Huge if it is before the heap
    if (heap_size && ((unsigned long)p & 15) == 0 && at < heap_size - HEADER_SIZE) {
        unsigned long size = size_of(block);
        if (!is_free(block) && (size & 15) == 0 && size >= MIN_BLOCK &&
            size <= heap_size - HEADER_SIZE - at && block_after(block)->before == size)
            return block;
    }
    print_error("%s: %p is not from malloc, was freed already, or the program wrote past the "
                "end of its memory\n", function, p);
    exit(1);
}

void *malloc(unsigned long size) {
    size = block_size(size);
    if (size == 0) return 0;
    block_t *block = find_free(size, 32);
    if (!block) {
        // If the kernel has nothing left, take the time to look at all blocks
        grow(size);
        block = find_free(size, ~0UL);
        if (!block) return 0;
    }
    take_from_list(block);
    block->size |= USED;
    cut(block, size);
    return memory_of(block);
}

void free(void *p) {
    if (p) shrink(release(check(p, "free")));
}

void *calloc(unsigned long count, unsigned long size) {
    unsigned long total;
    if (__builtin_mul_overflow(count, size, &total)) return 0;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *p, unsigned long size) {
    if (!p) return malloc(size);
    block_t *block = check(p, "realloc");
    unsigned long old = size_of(block);
    size = block_size(size);
    if (size == 0) return 0;

    // Stay in place if we can: use the free block after this one, or grow the heap if
    // this is the last block
    if (size > old) {
        block_t *after = block_after(block);
        if (after == end_marker() || (is_free(after) && block_after(after) == end_marker())) {
            grow(size - old);
            after = block_after(block);
        }
        if (is_free(after) && size_of(after) >= size - old) {
            take_from_list(after);
            set_size(block, old + size_of(after), USED);
        }
    }
    if (size <= size_of(block)) {
        block_t *rest = cut(block, size);
        if (rest) shrink(rest);
        return p;
    }

    void *copy = malloc(size - HEADER_SIZE);
    if (!copy) return 0;
    memcpy(copy, p, old - HEADER_SIZE);
    free(p);
    return copy;
}
