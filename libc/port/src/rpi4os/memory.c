// memory.c - Where malloc() gets its memory from

#define _GNU_SOURCE
#include <string.h>
#include <sys/mman.h>
#include "rpi4os_impl.h"

// malloc() gives memory back to the kernel as soon as a block of it is free. Many programs then
// ask for just as much again, over and over, and the kernel needs a while for that: it maps and
// clears each page. So keep a few of those blocks. They aren't cleared, which the patch for
// malloc() knows.
#define KEEP_BLOCKS 16
#define KEEP_SIZE   0x100000	// Bigger ones always go back
#define KEEP_TOTAL  0x400000

static struct { void *address; size_t size; } kept[KEEP_BLOCKS];	// The oldest one first
static int count;
static size_t total;

static void forget(int i)
{
	total -= kept[i].size;
	count--;
	memmove(&kept[i], &kept[i + 1], (count - i) * sizeof kept[0]);
}

static void return_oldest(void)
{
	munmap(kept[0].address, kept[0].size);
	forget(0);
}

// malloc() calls these instead of mmap() and munmap() (see patches/4-malloc.patch). Two threads
// are never in here at the same time, because there are no threads.
void *__rpi4os_malloc_map(void *address, size_t size, int protection, int flags, int fd, off_t offset)
{
	size = size + 4095 & -4096UL;
	for (int i = count - 1; i >= 0 && protection == (PROT_READ | PROT_WRITE); i--) {
		if (kept[i].size != size) continue;
		address = kept[i].address;
		forget(i);
		return address;
	}
	void *result = mmap(address, size, protection, flags, fd, offset);
	if (result == MAP_FAILED && count) {
		// Maybe this is what is missing
		while (count) return_oldest();
		result = mmap(address, size, protection, flags, fd, offset);
	}
	return result;
}

int __rpi4os_malloc_unmap(void *address, size_t size)
{
	size = size + 4095 & -4096UL;
	if (size > KEEP_SIZE) return munmap(address, size);
	while (count == KEEP_BLOCKS || total + size > KEEP_TOTAL) return_oldest();
	kept[count].address = address;
	kept[count++].size = size;
	total += size;
	return 0;
}
