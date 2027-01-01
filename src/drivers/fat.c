// fat.c - FAT32, the filesystem on the SD card (see fat.h)
//
// A FAT32 partition has three parts:
//   - A first sector that says how big everything is
//   - The FAT, a table with a number for every cluster. A cluster is a few sectors
//     that belong together. The number says which cluster comes next in the same
//     file, or that it is the last one. 0 means that the cluster is free. There is a
//     second copy of the table right behind it.
//   - The clusters, with the content of files and folders
//
// A folder is a file with a row of 32-byte slots. An entry is one slot with an 8.3
// name (such as LETTER~1.TXT), the size and the first cluster. If the real name
// doesn't fit in that, slots with parts of the long name go before it.
//
// The power can go off at any moment. fat_sync() writes in this order, so that the
// worst that can happen is that some clusters are lost to everyone:
//   1. Content, in clusters that nothing on the card leads to yet
//   2. The FAT, which connects those clusters
//   3. The entries in folders, which lead to them
// Clusters only become free after the entry that led to them is gone from the card.
//
// Nothing on the card can be trusted to be right: it can be damaged.

#include "fat.h"
#include "sd.h"
#include "memory.h"
#include "uart.h"
#include "syscall.h"
#include "timer.h"

#define SLOT_SIZE       32
#define SLOTS_PER_SECTOR (SD_SECTOR / SLOT_SIZE)
#define MAX_SLOTS       65536       // In one folder. The FAT32 standard says so.

// Bytes in the slot of an entry
#define SLOT_ATTRIBUTES 11
#define SLOT_CASE       12
#define SLOT_CHECKSUM   13          // Only in a part of a long name
#define SLOT_CREATED_TIME 14
#define SLOT_CREATED    16
#define SLOT_USED       18
#define SLOT_CLUSTER_HIGH 20
#define SLOT_CHANGED_TIME 22
#define SLOT_CHANGED    24
#define SLOT_CLUSTER_LOW 26
#define SLOT_FILE_SIZE  28

#define SLOT_END        0x00        // In the first byte: no more entries after this
#define SLOT_DELETED    0xE5

#define ATTR_READ_ONLY  0x01
#define ATTR_LABEL      0x08        // The name of the card, not a file
#define ATTR_FOLDER     0x10
#define ATTR_CHANGED    0x20        // For backup programs
#define ATTR_LONG_NAME  0x0F

#define CASE_LOWER_NAME 0x08        // Windows: the 8 or the 3 are really lower case
#define CASE_LOWER_TYPE 0x10

#define LONG_NAME_PART  13          // Characters in one slot
#define LONG_NAME_LAST  0x40        // Set in the number of the last part, which is first

#define CLUSTER_MASK    0x0FFFFFFFu // The other 4 bits aren't ours
#define LAST_CLUSTER    0x0FFFFFF8u // This or higher: the file ends here
#define FIRST_TIME      315532800UL // 1 January 1980, in seconds since 1970. FAT32 can't
                                    // have anything before that,
#define LAST_TIME       4354819198UL    // or after 2107.

static struct {
    int mounted;
    int failed;                     // A write failed, so we no longer know what is there
    unsigned int end;               // First sector after the partition
    unsigned int fat;               // Where the first FAT starts
    unsigned int fat_sectors;       // Size of each FAT
    unsigned int fats;              // How many copies
    unsigned int data;              // Where cluster 2, the first one, starts
    unsigned int cluster_sectors;
    unsigned int clusters;          // They have the numbers 2 to clusters + 1
    unsigned int info;              // Sector with the number of free clusters, or 0
    unsigned int free;
    int free_changed;
    unsigned int next;              // Where to look for a free cluster first
    int full;                       // There was none, last time we looked
} card;

static unsigned int get16(const unsigned char *p) { return p[0] | p[1] << 8; }
static unsigned int get32(const unsigned char *p) { return get16(p) | get16(p + 2) << 16; }

static void put16(unsigned char *p, unsigned int value) {
    p[0] = value;
    p[1] = value >> 8;
}

static void put32(unsigned char *p, unsigned int value) {
    put16(p, value);
    put16(p + 2, value >> 16);
}

// ---- Dates ----

// Days since 1 January 1970. Counting years from March puts the leap day at the end.
static unsigned long days_to(unsigned int year, unsigned int month, unsigned int day) {
    if (month <= 2) {
        year--;
        month += 12;
    }
    return 365UL * year + year / 4 - year / 100 + year / 400 + (153 * (month - 3) + 2) / 5 +
           day - 1 - 719468;
}

// Seconds since 1970 to the two numbers in a slot: time is 5 bits for the hour, 6 for the
// minute and 5 for the second / 2. date is 7 bits for the year - 1980, 4 and 5.
static void put_time(unsigned char *time, unsigned char *date, unsigned long seconds) {
    if (seconds < FIRST_TIME) seconds = FIRST_TIME;
    if (seconds > LAST_TIME) seconds = LAST_TIME;
    unsigned long days = seconds / 86400, left = seconds % 86400;
    unsigned int year = 1980, month = 1;
    while (days_to(year + 1, 1, 1) <= days) year++;
    while (month < 12 && days_to(year, month + 1, 1) <= days) month++;
    unsigned int day = days - days_to(year, month, 1) + 1;
    put16(date, (year - 1980) << 9 | month << 5 | day);
    if (time) put16(time, left / 3600 << 11 | left / 60 % 60 << 5 | left % 60 / 2);
}

static unsigned long get_time(const unsigned char *time, const unsigned char *date) {
    unsigned int t = get16(time), d = get16(date);
    unsigned int month = d >> 5 & 15, day = d & 31;
    if (month < 1 || month > 12 || day < 1) return FIRST_TIME;      // Damaged, or never set
    return days_to((d >> 9) + 1980, month, day) * 86400 +
           (t >> 11) * 3600UL + (t >> 5 & 63) * 60 + (t & 31) * 2;
}

static unsigned long now(void) { return clock_get() / 1000000; }

// ---- Cache ----

#define BUFFERS     128
#define MAX_RUN     16              // Sectors to read or write at once

// What a buffer has that isn't on the card yet, in the order to write it
typedef enum { NOTHING, CONTENT, TABLE, ENTRIES } change_t;

typedef struct {
    unsigned int sector;            // 0 = unused. That sector is never needed twice.
    unsigned int last_use;
    change_t change;
    unsigned char *bytes;
} buffer_t;

static buffer_t cache[BUFFERS];
static unsigned int uses;
static unsigned int changed_buffers;

static buffer_t *find_buffer(unsigned int sector) {
    for (int i = 0; i < BUFFERS; i++)
        if (cache[i].sector == sector) return &cache[i];
    return 0;
}

static void set_changed(buffer_t *buffer, change_t change) {
    if (!buffer->change) changed_buffers++;
    buffer->change = change;
}

// Write all buffers with one kind of change, lowest sector first
static int write_changes(change_t change) {
    while (1) {
        buffer_t *run[MAX_RUN];
        unsigned char *bytes[MAX_RUN];
        unsigned int count = 0;
        run[0] = 0;
        for (int i = 0; i < BUFFERS; i++)
            if (cache[i].change == change && (!run[0] || cache[i].sector < run[0]->sector))
                run[0] = &cache[i];
        if (!run[0]) return 0;

        for (buffer_t *next = run[0]; next && next->change == change; ) {
            run[count] = next;
            bytes[count++] = next->bytes;
            if (count == MAX_RUN) break;
            next = find_buffer(run[0]->sector + count);
        }
        unsigned int copies = change == TABLE ? card.fats : 1;
        for (unsigned int i = 0; i < copies; i++)
            if (sd_write(run[0]->sector + i * card.fat_sectors, count, bytes) != 0) return ERR_CARD;
        for (unsigned int i = 0; i < count; i++) run[i]->change = NOTHING;
        changed_buffers -= count;
    }
}

static int write_all(void) {
    if (card.failed) return ERR_CARD;
    if (write_changes(CONTENT) == 0 && write_changes(TABLE) == 0 && write_changes(ENTRIES) == 0)
        return 0;
    // Going on could make it worse
    card.failed = 1;
    uart_lock();
    uart_puts("\n[sd] The card can't be written any more. /sd doesn't work until the next boot.\n");
    uart_unlock();
    return ERR_CARD;
}

// Take the buffer that wasn't used for the longest time. At least half of them have
// no changes, so the last few dozen that were used stay as they are.
static buffer_t *take_buffer(unsigned int sector) {
    if (changed_buffers >= BUFFERS / 2 && write_all() != 0) return 0;
    buffer_t *oldest = 0;
    for (int i = 0; i < BUFFERS; i++)
        if (!cache[i].change && (!oldest || cache[i].last_use < oldest->last_use))
            oldest = &cache[i];
    oldest->sector = sector;
    oldest->last_use = ++uses;
    return oldest;
}

// Get a sector. If it has to come from the card, also read those after it, up to
// `run` sectors in total. Returns 0 on an error.
//
// A pointer to a buffer stays good for the next few calls. Call set_changed() right
// after changing something in it, before the next one.
static buffer_t *get_sector(unsigned int sector, unsigned int run) {
    if (card.failed || sector == 0 || (card.mounted && sector >= card.end)) return 0;
    buffer_t *buffer = find_buffer(sector);
    if (buffer) {
        buffer->last_use = ++uses;
        return buffer;
    }

    if (run > MAX_RUN) run = MAX_RUN;
    if (run > card.end - sector) run = card.end - sector;
    buffer_t *buffers[MAX_RUN];
    unsigned char *bytes[MAX_RUN];
    unsigned int count = 0;
    while (count == 0 || (count < run && !find_buffer(sector + count))) {
        buffers[count] = take_buffer(sector + count);
        if (!buffers[count]) break;
        bytes[count] = buffers[count]->bytes;
        count++;
    }
    int ok = count > 0 && sd_read(sector, count, bytes) == 0;
    // One of the others can be the bad one
    int first_ok = ok || (count > 1 && sd_read(sector, 1, bytes) == 0);
    for (unsigned int i = 0; i < count; i++)
        if (!(i == 0 ? first_ok : ok)) buffers[i]->sector = 0;
    return first_ok ? buffers[0] : 0;
}

// Get a buffer full of zeroes for a sector whose old content doesn't matter
static buffer_t *get_empty_sector(unsigned int sector) {
    if (card.failed || sector == 0 || sector >= card.end) return 0;
    buffer_t *buffer = find_buffer(sector);
    if (buffer) buffer->last_use = ++uses;
    else        buffer = take_buffer(sector);
    if (!buffer) return 0;
    for (int i = 0; i < SD_SECTOR; i += 4) put32(buffer->bytes + i, 0);
    return buffer;
}

int fat_needs_sync(void) {
    return changed_buffers > 0 && !card.failed;
}

int fat_sync(void) {
    if (!card.mounted || !fat_needs_sync()) return card.failed ? ERR_CARD : 0;
    if (card.free_changed && card.info) {
        buffer_t *info = get_sector(card.info, 1);
        if (info) {
            put32(info->bytes + 488, card.free);
            put32(info->bytes + 492, card.next);
            set_changed(info, ENTRIES);
        }
        card.free_changed = 0;
    }
    return write_all();
}

// ---- Clusters ----

static int is_cluster(unsigned int cluster) {
    return cluster >= 2 && cluster - 2 < card.clusters;
}

static unsigned int cluster_sector(unsigned int cluster) {
    return card.data + (cluster - 2) * card.cluster_sectors;
}

// Get the buffer that has a cluster's number in the FAT
static buffer_t *get_table(unsigned int cluster, unsigned int run) {
    unsigned int index = cluster / (SD_SECTOR / 4);
    if (run > card.fat_sectors - index) run = card.fat_sectors - index;
    return get_sector(card.fat + index, run);
}

static unsigned char *in_table(buffer_t *table, unsigned int cluster) {
    return table->bytes + cluster % (SD_SECTOR / 4) * 4;
}

// Get the cluster after this one. *next is 0 if it is the last one. Returns 0, or
// ERR_CARD.
static int next_cluster(unsigned int cluster, unsigned int *next) {
    buffer_t *table = get_table(cluster, 1);
    if (!table) return ERR_CARD;
    unsigned int value = get32(in_table(table, cluster)) & CLUSTER_MASK;
    *next = value >= LAST_CLUSTER ? 0 : value;
    return *next == 0 || is_cluster(value) ? 0 : ERR_CARD;
}

static int set_table(unsigned int cluster, unsigned int value) {
    buffer_t *table = get_table(cluster, 1);
    if (!table) return ERR_CARD;
    unsigned char *p = in_table(table, cluster);
    put32(p, (get32(p) & ~CLUSTER_MASK) | value);
    set_changed(table, TABLE);
    return 0;
}

// Take a free cluster, which becomes the last one of a file. Returns 0 if there is
// none, or on an error.
static unsigned int take_cluster(void) {
    if (card.full) return 0;
    unsigned int cluster = card.next;
    for (unsigned int i = 0; i < card.clusters; i++, cluster++) {
        if (!is_cluster(cluster)) cluster = 2;
        buffer_t *table = get_table(cluster, MAX_RUN);
        if (!table) return 0;
        if (get32(in_table(table, cluster)) & CLUSTER_MASK) continue;

        if (set_table(cluster, CLUSTER_MASK) != 0) return 0;
        card.next = cluster + 1;
        if (card.free > 0) card.free--;
        card.free_changed = 1;
        return cluster;
    }
    card.full = 1;
    return 0;
}

// Why did take_cluster() return 0?
static int no_cluster(void) {
    return card.full ? ERR_DISK_FULL : ERR_CARD;
}

void fat_free(unsigned int first, unsigned int size) {
    // Only as many as the size says. If the power went off while the file was growing,
    // there can be more in the chain, which another file has got since then.
    unsigned int cluster_bytes = card.cluster_sectors * SD_SECTOR;
    unsigned int count = size ? (size - 1) / cluster_bytes + 1 : card.clusters;
    for (unsigned int cluster = first; count > 0 && is_cluster(cluster); count--) {
        unsigned int next;
        int error = next_cluster(cluster, &next);
        buffer_t *table = get_table(cluster, 1);
        // If it is free already, the chain is damaged. Also ends a chain in a circle.
        if (!table || !(get32(in_table(table, cluster)) & CLUSTER_MASK)) return;
        if (set_table(cluster, 0) != 0) return;
        if (cluster < card.next) card.next = cluster;
        if (card.free < card.clusters) card.free++;
        card.free_changed = 1;
        card.full = 0;
        if (error) return;
        cluster = next;
    }
}

// Find cluster number `index` of a file. *cluster is 0 if the file is shorter.
// Returns 0, or ERR_CARD.
static int find_cluster(fat_file_t *file, unsigned int index, unsigned int *cluster) {
    unsigned int at = 0, current = file->first;
    if (file->near_cluster && file->near_index <= index) {
        at = file->near_index;
        current = file->near_cluster;
    }
    *cluster = 0;
    if (current == 0) return 0;
    if (!is_cluster(current)) return ERR_CARD;
    while (1) {
        file->near_index = at;
        file->near_cluster = current;
        if (at == index) break;
        if (next_cluster(current, &current) != 0) return ERR_CARD;
        if (current == 0) return 0;
        at++;
    }
    *cluster = current;
    return 0;
}

// The same, but if that is after the end of the file, add a cluster to it. For the
// reason in fat_free(), don't use one that is in the chain already.
static int find_or_add_cluster(fat_file_t *file, unsigned int index, unsigned int *cluster) {
    if ((unsigned long)index * card.cluster_sectors * SD_SECTOR < file->size)
        return find_cluster(file, index, cluster) == 0 && *cluster ? 0 : ERR_CARD;
    unsigned int last = 0;
    if (index > 0 && (find_cluster(file, index - 1, &last) != 0 || !last)) return ERR_CARD;
    *cluster = take_cluster();
    if (!*cluster) return no_cluster();
    if (index == 0) {
        file->first = *cluster;
    } else if (set_table(last, *cluster) != 0) {
        return ERR_CARD;
    }
    file->near_index = index;
    file->near_cluster = *cluster;
    return 0;
}

// ---- Content of files ----

// Write what we know about a file to its entry
static int update_entry(fat_file_t *file) {
    if (file->sector == 0) return 0;    // Deleted
    buffer_t *buffer = get_sector(file->sector, 1);
    if (!buffer) return ERR_CARD;
    unsigned char *slot = buffer->bytes + file->offset;
    put16(slot + SLOT_CLUSTER_HIGH, file->first >> 16);
    put16(slot + SLOT_CLUSTER_LOW, file->first);
    put32(slot + SLOT_FILE_SIZE, file->size);
    put_time(slot + SLOT_CHANGED_TIME, slot + SLOT_CHANGED, file->changed);
    put_time(0, slot + SLOT_USED, file->changed);
    if (!(slot[SLOT_ATTRIBUTES] & ATTR_FOLDER)) slot[SLOT_ATTRIBUTES] |= ATTR_CHANGED;
    set_changed(buffer, ENTRIES);
    return 0;
}

int fat_set_time(fat_file_t *file, unsigned long seconds) {
    if (seconds < FIRST_TIME) seconds = FIRST_TIME;
    if (seconds > 0xFFFFFFFF) seconds = 0xFFFFFFFF;
    file->changed = seconds;
    return update_entry(file);
}

long fat_read(fat_file_t *file, unsigned int offset, unsigned long wanted,
              const unsigned char **data) {
    unsigned int cluster_bytes = card.cluster_sectors * SD_SECTOR;
    unsigned int index = offset / cluster_bytes;
    unsigned int in_cluster = offset % cluster_bytes / SD_SECTOR;
    unsigned int in_sector = offset % SD_SECTOR;
    unsigned int cluster;
    if (offset >= file->size) return ERR_CARD;
    if (find_cluster(file, index, &cluster) != 0 || !cluster) return ERR_CARD;
    unsigned int sector = cluster_sector(cluster) + in_cluster;

    if (wanted > file->size - offset) wanted = file->size - offset;
    if (!find_buffer(sector)) {
        // How many of the sectors that we need are next to each other?
        unsigned long run = (in_sector + wanted + SD_SECTOR - 1) / SD_SECTOR;
        if (run > MAX_RUN) run = MAX_RUN;
        unsigned long together = card.cluster_sectors - in_cluster;
        while (together < run) {
            unsigned int next;
            if (find_cluster(file, ++index, &next) != 0 || next != cluster + 1) break;
            cluster = next;
            together += card.cluster_sectors;
        }
        if (run > together) run = together;
        if (!get_sector(sector, run)) return ERR_CARD;
    }
    buffer_t *buffer = get_sector(sector, 1);
    if (!buffer) return ERR_CARD;
    *data = buffer->bytes + in_sector;
    unsigned long n = SD_SECTOR - in_sector;
    return n < wanted ? n : wanted;
}

long fat_write(fat_file_t *file, unsigned int offset, const void *data, unsigned long size) {
    const unsigned char *from = data;
    unsigned int cluster_bytes = card.cluster_sectors * SD_SECTOR;
    if (offset > file->size) return ERR_CARD;
    if (size > 0xFFFFFFFFu - offset) size = 0xFFFFFFFFu - offset;   // 4GB at most

    unsigned long done = 0;
    int error = 0;
    while (done < size) {
        unsigned int in_sector = offset % SD_SECTOR;
        unsigned long n = SD_SECTOR - in_sector;
        if (n > size - done) n = size - done;

        unsigned int cluster;
        if ((error = find_or_add_cluster(file, offset / cluster_bytes, &cluster)) != 0) break;
        unsigned int sector = cluster_sector(cluster) + offset % cluster_bytes / SD_SECTOR;
        // After the end of the file, the sector has something old that was deleted
        buffer_t *buffer = n == SD_SECTOR || offset - in_sector >= file->size
                               ? get_empty_sector(sector) : get_sector(sector, 1);
        if (!buffer) {
            error = ERR_CARD;
            break;
        }
        for (unsigned long i = 0; i < n; i++)
            buffer->bytes[in_sector + i] = from ? from[done + i] : 0;
        set_changed(buffer, CONTENT);

        done += n;
        offset += n;
        if (offset > file->size) file->size = offset;
    }
    file->changed = now();
    // Also if it failed: it can have a new cluster
    if (update_entry(file) != 0) return ERR_CARD;
    return done ? (long)done : error;
}

int fat_truncate(fat_file_t *file) {
    file->changed = now();
    if (file->size == 0 && file->first == 0) return update_entry(file);
    unsigned int first = file->first, size = file->size;
    file->first = 0;
    file->size = 0;
    file->near_cluster = 0;
    // First the card has to forget that these clusters are in the file
    if (update_entry(file) != 0 || fat_sync() != 0) return ERR_CARD;
    fat_free(first, size);
    return 0;
}

int fat_shrink(fat_file_t *file, unsigned int size) {
    if (size == 0) return fat_truncate(file);
    unsigned int cluster_bytes = card.cluster_sectors * SD_SECTOR;
    unsigned int old_size = file->size;
    unsigned int last_index = (size - 1) / cluster_bytes;
    unsigned int last, next;
    // First, because nothing has changed yet if this fails
    if (find_cluster(file, last_index, &last) != 0 || !last) return ERR_CARD;
    file->size = size;
    file->changed = now();
    // As in fat_truncate(). What is in the chain after the size doesn't count.
    if (update_entry(file) != 0 || fat_sync() != 0) return ERR_CARD;
    if ((old_size - 1) / cluster_bytes == last_index) return 0;
    if (next_cluster(last, &next) != 0) return ERR_CARD;
    if (!next) return 0;
    // And then the chain has to end there, before another file can get the rest. They can be
    // in two sectors of the table.
    if (set_table(last, CLUSTER_MASK) != 0 || fat_sync() != 0) return ERR_CARD;
    fat_free(next, old_size - (last_index + 1) * cluster_bytes);
    return 0;
}

// ---- Names ----

static char to_upper(char c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static char to_lower(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int same_name(const char *a, const char *b) {
    while (*a && to_upper(*a) == to_upper(*b)) { a++; b++; }
    return to_upper(*a) == to_upper(*b);
}

static int length(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

// "LETTER~1TXT", as it is in a slot, to "LETTER~1.TXT". text needs 13 bytes.
static void short_to_text(const unsigned char *slot, char *text) {
    int n = 0;
    for (int part = 0; part < 2; part++) {
        int start = part ? 8 : 0, end = part ? 11 : 8;
        int lower = slot[SLOT_CASE] & (part ? CASE_LOWER_TYPE : CASE_LOWER_NAME);
        while (end > start && slot[end - 1] == ' ') end--;
        if (part && end > start) text[n++] = '.';
        for (int i = start; i < end; i++) {
            char c = slot[i];
            // Letters we can't show, or that would mean something to the shell
            if (c <= ' ' || c > '~' || c == '/') c = '_';
            text[n++] = lower ? to_lower(c) : c;
        }
    }
    text[n] = '\0';
}

static int short_checksum(const unsigned char *name) {
    unsigned char sum = 0;
    for (int i = 0; i < 11; i++) sum = (sum << 7 | sum >> 1) + name[i];
    return sum;
}

// Where the 13 characters are in a slot with a part of a long name
static const unsigned char long_offsets[LONG_NAME_PART] = {
    1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30
};

// ---- Folders ----

// Get a slot. Returns 1, 0 if the folder's clusters end before it, or ERR_CARD.
static int get_slot(fat_file_t *dir, unsigned int index, buffer_t **buffer, unsigned char **slot) {
    unsigned int per_cluster = card.cluster_sectors * SLOTS_PER_SECTOR;
    unsigned int cluster;
    if (index >= MAX_SLOTS) return 0;
    if (find_cluster(dir, index / per_cluster, &cluster) != 0) return ERR_CARD;
    if (!cluster) return 0;
    unsigned int in_cluster = index % per_cluster / SLOTS_PER_SECTOR;
    *buffer = get_sector(cluster_sector(cluster) + in_cluster, card.cluster_sectors - in_cluster);
    if (!*buffer) return ERR_CARD;
    *slot = (*buffer)->bytes + index % SLOTS_PER_SECTOR * SLOT_SIZE;
    return 1;
}

// A long name while we put its parts together
typedef struct {
    char text[FAT_NAME_MAX];
    int next;               // Number of the part that should come now. 0: complete.
    int good;               // We can use it, as far as we have it
    int checksum;
    unsigned int slots;
} long_name_t;

static void add_part(long_name_t *name, const unsigned char *slot) {
    int number = slot[0] & ~LONG_NAME_LAST;
    if (slot[0] & LONG_NAME_LAST) {
        int end = number * LONG_NAME_PART;
        name->text[end < FAT_NAME_MAX ? end : FAT_NAME_MAX - 1] = '\0';
        name->next = number;
        name->good = 1;
        name->checksum = slot[SLOT_CHECKSUM];
        name->slots = 0;
    }
    if (number == 0 || number != name->next || slot[SLOT_CHECKSUM] != name->checksum) {
        name->good = 0;     // Something is missing
        name->slots = 0;
        name->next = -1;
        return;
    }
    name->next--;
    name->slots++;
    for (int i = 0; i < LONG_NAME_PART; i++) {
        unsigned int c = get16(slot + long_offsets[i]);
        int at = (number - 1) * LONG_NAME_PART + i;
        if (c == 0) {
            if (at < FAT_NAME_MAX) name->text[at] = '\0';
            break;
        }
        // If it is too long or has other letters than ours, we use the short name
        if (at >= FAT_NAME_MAX - 1 || c < ' ' || c > '~' || c == '/') name->good = 0;
        else name->text[at] = c;
    }
}

// Like fat_next(), and also gives the 8.3 name (13 bytes)
static int next_entry(fat_file_t *dir, unsigned int *position, fat_entry_t *entry,
                      char *short_name) {
    long_name_t name;
    name.good = 0;
    name.slots = 0;
    name.next = -1;
    name.checksum = 0;

    while (1) {
        buffer_t *buffer;
        unsigned char *slot;
        unsigned int index = *position;
        int result = get_slot(dir, index, &buffer, &slot);
        if (result <= 0) return result;
        if (slot[0] == SLOT_END) return 0;
        (*position)++;

        int attributes = slot[SLOT_ATTRIBUTES];
        if (slot[0] != SLOT_DELETED && (attributes & 0x3F) == ATTR_LONG_NAME) {
            add_part(&name, slot);
            continue;
        }
        // "." and ".." are only in folders. fs.c does those itself.
        if (slot[0] == SLOT_DELETED || (attributes & ATTR_LABEL) || slot[0] == '.') {
            name.good = 0;
            name.slots = 0;
            name.next = -1;
            continue;
        }

        // A system that doesn't know long names can have changed only the short one
        int has_long = name.next == 0 && name.checksum == short_checksum(slot);
        short_to_text(slot, short_name);
        const char *text = has_long && name.good && name.text[0] ? name.text : short_name;
        int n = 0;
        for (; text[n]; n++) entry->name[n] = text[n];
        entry->name[n] = '\0';

        fat_file_t *file = &entry->file;
        entry->is_dir = (attributes & ATTR_FOLDER) != 0;
        file->first = (get16(slot + SLOT_CLUSTER_HIGH) << 16 | get16(slot + SLOT_CLUSTER_LOW)) &
                      CLUSTER_MASK;
        file->size = entry->is_dir ? 0 : get32(slot + SLOT_FILE_SIZE);
        file->read_only = (attributes & ATTR_READ_ONLY) != 0;
        file->changed = get_time(slot + SLOT_CHANGED_TIME, slot + SLOT_CHANGED);
        file->sector = buffer->sector;
        file->offset = slot - buffer->bytes;
        file->slots = 1 + (has_long ? name.slots : 0);
        file->slot = index + 1 - file->slots;
        file->near_index = 0;
        file->near_cluster = 0;
        return 1;
    }
}

int fat_next(fat_file_t *dir, unsigned int *position, fat_entry_t *entry) {
    char short_name[13];
    return next_entry(dir, position, entry, short_name);
}

int fat_find(fat_file_t *dir, const char *name, fat_entry_t *entry) {
    char short_name[13];
    unsigned int position = 0;
    int result;
    while ((result = next_entry(dir, &position, entry, short_name)) > 0)
        if (same_name(entry->name, name) || same_name(short_name, name)) return 1;
    return result;
}

// ---- Creating and deleting ----

static int is_in(char c, const char *set) {
    for (; *set; set++)
        if (c == *set) return 1;
    return 0;
}

// FAT32 doesn't allow all names
static int name_allowed(const char *name) {
    int n = length(name);
    if (n == 0 || n >= FAT_NAME_MAX) return 0;
    for (int i = 0; i < n; i++)
        if (name[i] < ' ' || name[i] > '~' || is_in(name[i], "\"*/:<>?\\|")) return 0;
    // Windows can't open these. This also refuses "." and "..".
    return name[n - 1] != '.' && name[n - 1] != ' ' && name[0] != ' ';
}

// Make the 8.3 name (11 bytes) for a name. Returns 1 if nothing got lost, except that
// lower case becomes upper case.
static int make_short(const char *name, unsigned char *out) {
    int exact = 1, dot = -1, n = 0;
    for (int i = 0; name[i]; i++)
        if (name[i] == '.') dot = i;
    if (dot == 0) dot = -1;                 // ".profile" has no type

    for (int i = 0; i < 11; i++) out[i] = ' ';
    for (int i = 0; name[i]; i++) {
        if (i == dot) {
            n = 8;
            continue;
        }
        if (name[i] == ' ' || name[i] == '.') {
            exact = 0;
            continue;
        }
        if (n == (dot >= 0 && i > dot ? 11 : 8)) {
            exact = 0;                      // This part is full
            continue;
        }
        if (is_in(name[i], "+,;=[]")) exact = 0;
        out[n++] = is_in(name[i], "+,;=[]") ? '_' : to_upper(name[i]);
    }
    if (out[0] == ' ') {
        out[0] = '_';
        exact = 0;
    }
    return exact;
}

// Is this 8.3 name in the folder? Returns 1, 0, or ERR_CARD.
static int short_exists(fat_file_t *dir, const unsigned char *name) {
    unsigned char padded[SLOT_CASE + 1];
    for (int i = 0; i < 11; i++) padded[i] = name[i];
    padded[SLOT_CASE] = 0;
    char text[13];
    short_to_text(padded, text);

    // As text and also against long names: a user could mean either
    fat_entry_t entry;
    return fat_find(dir, text, &entry);
}

// Make the 8.3 name unique with a number: LETTER~1.TXT. After a few of those, make
// it from the whole name, so that many files with similar names stay fast.
static int make_unique(fat_file_t *dir, const char *name, unsigned char *out) {
    unsigned int hash = 5381;
    for (int i = 0; name[i]; i++) hash = hash * 33 + (unsigned char)name[i];

    int used = 0;
    while (used < 8 && out[used] != ' ') used++;
    for (unsigned int attempt = 1; attempt < 200; attempt++) {
        int at;
        if (attempt <= 4) {
            at = used < 6 ? used : 6;
            out[at++] = '~';
            out[at++] = '0' + attempt;
        } else {
            at = used < 2 ? used : 2;
            unsigned int number = (hash + attempt * 40503) & 0xFFFF;
            for (int shift = 12; shift >= 0; shift -= 4)
                out[at++] = "0123456789ABCDEF"[number >> shift & 0xF];
            out[at++] = '~';
            out[at++] = '1';
        }
        while (at < 8) out[at++] = ' ';
        int exists = short_exists(dir, out);
        if (exists <= 0) return exists;
    }
    return ERR_NAME;
}

// Add a cluster of empty slots to a folder
static int grow_folder(fat_file_t *dir, unsigned int index) {
    unsigned int cluster = take_cluster();
    if (!cluster) return no_cluster();
    for (unsigned int i = 0; i < card.cluster_sectors; i++) {
        buffer_t *buffer = get_empty_sector(cluster_sector(cluster) + i);
        if (!buffer) return ERR_CARD;
        set_changed(buffer, CONTENT);
    }
    // The empty slots must be on the card before the folder leads to them
    unsigned int last;
    if (fat_sync() != 0) return ERR_CARD;
    if (find_cluster(dir, index - 1, &last) != 0 || !last) return ERR_CARD;
    if (set_table(last, cluster) != 0) return ERR_CARD;
    return fat_sync();
}

// Find free slots next to each other. Returns the first one, or an error.
static long find_slots(fat_file_t *dir, unsigned int count) {
    unsigned int per_cluster = card.cluster_sectors * SLOTS_PER_SECTOR;
    unsigned int found = 0;
    int after_end = 0;      // From here, all are free, whatever is in them
    for (unsigned int index = 0; index < MAX_SLOTS; index++) {
        buffer_t *buffer;
        unsigned char *slot;
        int result = get_slot(dir, index, &buffer, &slot);
        if (result == 0 && index > 0 && index % per_cluster == 0) {
            int error = grow_folder(dir, index / per_cluster);
            if (error) return error;
            result = get_slot(dir, index, &buffer, &slot);
        }
        if (result <= 0) return result < 0 ? result : ERR_DISK_FULL;
        if (slot[0] == SLOT_END) after_end = 1;
        if (after_end && slot[0] != SLOT_END) {
            slot[0] = SLOT_END;     // So that the end is still the end when we move it
            set_changed(buffer, ENTRIES);
        }
        found = after_end || slot[0] == SLOT_DELETED ? found + 1 : 0;
        if (found < count) continue;

        // The slot after ours becomes the end
        if (after_end && get_slot(dir, index + 1, &buffer, &slot) == 1 && slot[0] != SLOT_END) {
            slot[0] = SLOT_END;
            set_changed(buffer, ENTRIES);
        }
        return index + 1 - count;
    }
    return ERR_DISK_FULL;       // The folder can't have more
}

static void fill_slot(unsigned char *slot, const unsigned char *short_name, int attributes,
                      unsigned int cluster) {
    for (int i = 0; i < SLOT_SIZE; i++) slot[i] = i < 11 ? short_name[i] : 0;
    slot[SLOT_ATTRIBUTES] = attributes;
    put_time(slot + SLOT_CREATED_TIME, slot + SLOT_CREATED, now());
    put_time(slot + SLOT_CHANGED_TIME, slot + SLOT_CHANGED, now());
    put_time(0, slot + SLOT_USED, now());
    put16(slot + SLOT_CLUSTER_HIGH, cluster >> 16);
    put16(slot + SLOT_CLUSTER_LOW, cluster);
}

// Make the first cluster of a new folder, with "." (itself) and ".." (where it is in)
static unsigned int make_folder(unsigned int parent) {
    unsigned int cluster = take_cluster();
    if (!cluster) return 0;
    for (unsigned int i = 0; i < card.cluster_sectors; i++) {
        buffer_t *buffer = get_empty_sector(cluster_sector(cluster) + i);
        if (!buffer) return 0;
        if (i == 0) {
            fill_slot(buffer->bytes, (const unsigned char *)".          ", ATTR_FOLDER, cluster);
            fill_slot(buffer->bytes + SLOT_SIZE, (const unsigned char *)"..         ",
                      ATTR_FOLDER, parent);
        }
        set_changed(buffer, CONTENT);
    }
    return cluster;
}

// Write a new entry, with a name that isn't there yet. *slot, *slots: where it is.
static int add_entry(fat_file_t *dir, const char *name, int attributes, unsigned int cluster,
                     unsigned int *first_slot, unsigned int *slots) {
    unsigned char short_name[SLOT_CASE + 1];
    char text[13];
    int exact = make_short(name, short_name);
    int error = exact ? 0 : make_unique(dir, name, short_name);
    if (error) return error;
    short_name[SLOT_CASE] = 0;
    short_to_text(short_name, text);
    int same = 1;           // Even without a long name?
    for (int i = 0; same && (name[i] || text[i]); i++) same = name[i] == text[i];
    unsigned int parts = same ? 0 : (length(name) + LONG_NAME_PART - 1) / LONG_NAME_PART;

    long first = find_slots(dir, parts + 1);
    if (first < 0) return first;
    *first_slot = first;
    *slots = parts + 1;

    int checksum = short_checksum(short_name);
    for (unsigned int i = 0; i <= parts; i++) {
        buffer_t *buffer;
        unsigned char *slot;
        if (get_slot(dir, first + i, &buffer, &slot) != 1) return ERR_CARD;
        if (i == parts) {
            fill_slot(slot, short_name, attributes, cluster);
        } else {
            unsigned int number = parts - i;
            for (int b = 0; b < SLOT_SIZE; b++) slot[b] = 0;
            slot[0] = number | (i == 0 ? LONG_NAME_LAST : 0);
            slot[SLOT_ATTRIBUTES] = ATTR_LONG_NAME;
            slot[SLOT_CHECKSUM] = checksum;
            // After the name comes a 0, and then all ones
            int size = length(name);
            for (int c = 0; c < LONG_NAME_PART; c++) {
                int at = (number - 1) * LONG_NAME_PART + c;
                put16(slot + long_offsets[c], at < size ? name[at] : at == size ? 0 : 0xFFFF);
            }
        }
        set_changed(buffer, ENTRIES);
    }
    return 0;
}

int fat_create(fat_file_t *dir, const char *name, int is_dir, fat_entry_t *entry) {
    if (!name_allowed(name)) return ERR_NAME;
    int found = fat_find(dir, name, entry);
    if (found != 0) return found < 0 ? found : ERR_EXISTS;

    unsigned int cluster = 0, first, slots;
    if (is_dir) {
        // A folder in the root says 0 instead of the root's cluster
        cluster = make_folder(dir->sector ? dir->first : 0);
        if (!cluster) return no_cluster();
    }
    int error = add_entry(dir, name, is_dir ? ATTR_FOLDER : ATTR_CHANGED, cluster, &first, &slots);
    if (error) {
        if (cluster) fat_free(cluster, 1);
        return error;
    }
    // The empty slots of a new folder must be on the card before one of them is used
    if (is_dir && fat_sync() != 0) return ERR_CARD;
    return fat_find(dir, name, entry) == 1 ? 0 : ERR_CARD;
}

int fat_remove(fat_file_t *dir, fat_file_t *file) {
    for (unsigned int i = 0; i < file->slots; i++) {
        buffer_t *buffer;
        unsigned char *slot;
        if (get_slot(dir, file->slot + i, &buffer, &slot) != 1) return ERR_CARD;
        slot[0] = SLOT_DELETED;
        set_changed(buffer, ENTRIES);
    }
    file->sector = 0;
    // The card must have forgotten the file before others can get its clusters
    return fat_sync();
}

// Move what we know about a file to another entry, and delete the one that it has. Until the
// second one is done, both lead to the same content. If the power goes off in between, the
// file has two names, which is better than none.
static int move_entry(fat_file_t *from, fat_file_t *file, buffer_t *buffer, unsigned int offset,
                      unsigned int slot, unsigned int slots) {
    fat_file_t old;
    old.slot = file->slot;
    old.slots = file->slots;
    unsigned int old_sector = file->sector;
    file->sector = buffer->sector;
    file->offset = offset;
    file->slot = slot;
    file->slots = slots;
    int same = file->sector == old_sector;      // Then one write does both
    if (update_entry(file) != 0 || (!same && fat_sync() != 0)) return ERR_CARD;
    return fat_remove(from, &old);
}

int fat_rename(fat_file_t *from, fat_file_t *file, int is_dir, fat_file_t *to, const char *name,
               fat_file_t *target) {
    if (!name_allowed(name)) return ERR_NAME;
    buffer_t *buffer;
    unsigned char *slot;
    unsigned int index, slots;
    unsigned int old_first = file->first;
    if (target) {
        // Its entry gets our content. That is one write, so the name always leads to either
        // the old file or the new one.
        index = target->slot;
        slots = target->slots;
        target->sector = 0;
    } else {
        int error = add_entry(to, name, 0, file->first, &index, &slots);
        if (error) return error;
    }
    if (get_slot(to, index + slots - 1, &buffer, &slot) != 1) return ERR_CARD;
    slot[SLOT_ATTRIBUTES] = is_dir ? ATTR_FOLDER : file->read_only ? ATTR_READ_ONLY : 0;
    int error = move_entry(from, file, buffer, slot - buffer->bytes, index, slots);
    if (error || !is_dir || from->first == to->first) return error;

    // A folder knows which one it is in
    buffer = get_sector(cluster_sector(old_first), 1);
    if (!is_cluster(old_first) || !buffer) return ERR_CARD;
    slot = buffer->bytes + SLOT_SIZE;
    unsigned int parent = to->sector ? to->first : 0;
    put16(slot + SLOT_CLUSTER_HIGH, parent >> 16);
    put16(slot + SLOT_CLUSTER_LOW, parent);
    set_changed(buffer, ENTRIES);
    return fat_sync();
}

// ---- Mounting ----

// Read the first sector of a partition. Returns 0, or what is wrong with it.
static const char *read_partition(unsigned int start) {
    buffer_t *buffer = get_sector(start, 1);
    if (!buffer) return "can't read the card";
    const unsigned char *b = buffer->bytes;
    if (get16(b + 510) != 0xAA55 || get16(b + 11) != SD_SECTOR ||
        get16(b + 17) != 0 || get16(b + 22) != 0)       // These two are only for FAT16
        return "it has no FAT32 partition";

    unsigned int cluster_sectors = b[13];
    unsigned int reserved = get16(b + 14);
    unsigned int fats = b[16];
    unsigned long total = get16(b + 19) ? get16(b + 19) : get32(b + 32);
    unsigned long fat_sectors = get32(b + 36);
    unsigned int root = get32(b + 44);
    unsigned int info = get16(b + 48);
    unsigned long before = reserved + fats * fat_sectors;
    const char *damaged = "its FAT32 partition is damaged";
    if (cluster_sectors == 0 || (cluster_sectors & (cluster_sectors - 1)) || reserved == 0 ||
        fats == 0 || fats > 2 || fat_sectors == 0 || before >= total ||
        total > sd_sectors() - start)
        return damaged;
    unsigned long clusters = (total - before) / cluster_sectors;
    if (clusters == 0 || clusters + 2 > fat_sectors * (SD_SECTOR / 4) || clusters + 2 > 0x0FFFFFF0)
        return damaged;
    if (get16(b + 40) & 0x80) return "it uses only one of its FATs, which I can't do";

    card.end = start + total;
    card.fat = start + reserved;
    card.fat_sectors = fat_sectors;
    card.fats = fats;
    card.data = start + before;
    card.cluster_sectors = cluster_sectors;
    card.clusters = clusters;
    card.info = info && info < reserved ? start + info : 0;
    card.next = 2;
    if (!is_cluster(root)) return damaged;
    return 0;
}

static int count_free(void) {
    card.free = 0;
    for (unsigned int cluster = 2; cluster < card.clusters + 2; ) {
        buffer_t *table = get_table(cluster, MAX_RUN);
        if (!table) return ERR_CARD;
        do {
            if (!(get32(in_table(table, cluster)) & CLUSTER_MASK)) card.free++;
            cluster++;
        } while (cluster < card.clusters + 2 && cluster % (SD_SECTOR / 4));
    }
    card.free_changed = 1;
    return 0;
}

const char *fat_mount(fat_file_t *root) {
    if (sd_init() != 0) return "there is none, or it doesn't answer";

    unsigned char *memory = page_alloc_n(BUFFERS * SD_SECTOR / PAGE_SIZE);
    if (!memory) return "not enough memory";
    for (int i = 0; i < BUFFERS; i++) cache[i].bytes = memory + i * SD_SECTOR;

    // Sector 0 has a list of up to 4 partitions. Its number means "unused" in the
    // cache, so read it directly.
    unsigned int starts[4] = { 0, 0, 0, 0 };
    card.end = sd_sectors();
    const char *error = "can't read the card";
    if (sd_read(0, 1, &memory) == 0) {
        error = "it has no FAT32 partition";
        if (get16(memory + 510) == 0xAA55) {
            for (int i = 0; i < 4; i++) {
                const unsigned char *partition = memory + 446 + i * 16;
                if (partition[4] == 0x0B || partition[4] == 0x0C)
                    starts[i] = get32(partition + 8);
            }
        }
    }
    unsigned int start = 0;
    for (int i = 0; i < 4 && !start; i++) {
        if (starts[i] == 0) continue;
        error = read_partition(starts[i]);
        if (!error) start = starts[i];
    }
    if (error) {
        page_free_n(memory, BUFFERS * SD_SECTOR / PAGE_SIZE);
        return error;
    }
    card.mounted = 1;

    *root = (fat_file_t){ 0 };
    root->first = get32(get_sector(start, 1)->bytes + 44);

    // The partition remembers how much is free. If that can't be right, count.
    buffer_t *info = card.info ? get_sector(card.info, 1) : 0;
    if (info && get32(info->bytes) == 0x41615252 && get32(info->bytes + 484) == 0x61417272) {
        card.free = get32(info->bytes + 488);
        unsigned int next = get32(info->bytes + 492);
        if (is_cluster(next)) card.next = next;
    } else {
        card.info = 0;
        card.free = 0xFFFFFFFF;
    }
    if (card.free > card.clusters) count_free();
    return 0;
}

void fat_space(unsigned long *total, unsigned long *free) {
    unsigned long cluster_bytes = card.cluster_sectors * SD_SECTOR;
    *total = card.mounted ? card.clusters * cluster_bytes : 0;
    *free = card.mounted ? card.free * cluster_bytes : 0;
}
