// heaptest.c - Tests malloc, realloc and free with random sizes
//
// Every piece of memory is filled with its own number. If two of them ever overlap, or
// realloc() loses something, a number is wrong.

#include "user.h"

#define PIECES 500

static struct {
    unsigned char *memory;
    unsigned long size;
    unsigned char number;
} pieces[PIECES];

static unsigned long seed;

static unsigned long random(unsigned long limit) {
    seed = seed * 6364136223846793005UL + 1442695040888963407UL;
    return (seed >> 33) % limit;
}

// Mostly small, sometimes up to 1MB
static unsigned long random_size(void) {
    unsigned long kind = random(100);
    return random(kind < 80 ? 200 : kind < 98 ? 5000 : 1024 * 1024);
}

static void check(int i, unsigned long size) {
    for (unsigned long at = 0; at < size; at++) {
        if (pieces[i].memory[at] == pieces[i].number) continue;
        print_error("heaptest: byte %lu of %lu at %p is wrong\n", at, size, pieces[i].memory);
        exit(1);
    }
}

int main(int argc, char *argv[]) {
    int rounds = argc > 1 ? parse_number(argv[1]) : 20000;
    if (rounds == 0 || argc > 2) {
        print_error("Usage: heaptest [ROUNDS]\n");
        return 1;
    }
    system_info_t info;
    system_info(&info);
    seed = info.uptime;

    unsigned long in_use = 0, most = 0;
    for (int round = 0; round < rounds; round++) {
        int i = random(PIECES);
        unsigned long old = pieces[i].size, size = random_size();
        unsigned char *memory;
        if (!pieces[i].memory) {
            memory = malloc(size);
            old = 0;
        } else if (random(3) == 0) {
            memory = realloc(pieces[i].memory, size);
        } else {
            check(i, old);
            free(pieces[i].memory);
            pieces[i].memory = 0;
            pieces[i].size = 0;
            in_use -= old;
            continue;
        }
        if (!memory) {
            print_error("heaptest: not enough memory\n");
            return 1;
        }
        pieces[i].memory = memory;
        pieces[i].size = size;
        check(i, old < size ? old : size);
        pieces[i].number = round;
        memset(memory, round, size);
        in_use += size - old;
        if (in_use > most) most = in_use;
    }
    for (int i = 0; i < PIECES; i++) {
        if (pieces[i].memory) check(i, pieces[i].size);
        free(pieces[i].memory);
    }
    printf("%d rounds went well, with up to %lu KB in use\n", rounds, most / 1024);
    return 0;
}
