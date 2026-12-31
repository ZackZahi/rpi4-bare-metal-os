// sd.h - SD card driver
//
// Reads and writes the card in sectors of 512 bytes. Only fat.c uses it, and that
// makes sure that one task at a time does. A task that has to wait long for the
// card sleeps, so not while holding a spinlock.

#ifndef SD_H
#define SD_H

#define SD_SECTOR 512

// Find the card and get it ready. Returns 0, or -1 if there is no card that works.
// Needs the scheduler and interrupts.
int sd_init(void);

// Size of the card, in sectors
unsigned int sd_sectors(void);

// Copy count sectors that follow each other on the card, each to or from its own
// buffer, which must be 4-byte aligned. Returns 0, or -1 if it still failed after a
// few attempts. Then a write can have changed some of the sectors.
int sd_read(unsigned int sector, unsigned int count, unsigned char *const buffers[]);
int sd_write(unsigned int sector, unsigned int count, unsigned char *const buffers[]);

#endif // SD_H
