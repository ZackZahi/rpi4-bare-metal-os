// sd.c - SD card driver for the Pi 4's SD host controller (see sd.h)
//
// The controller follows the SDHCI standard. We put a command and its argument in
// registers, it sends them to the card, and sets bits in INTERRUPT as it goes on.
// The data goes through one register, 4 bytes at a time, without DMA. We look at
// INTERRUPT ourselves instead of getting an interrupt.
//
// The Pi 4 has two of these controllers. Its card slot is on EMMC2. QEMU has the card
// on the older one, EMMC1, so we try both. (On a real Pi, EMMC1 is for the Wi-Fi
// chip, which doesn't answer the commands for SD cards.)
//
// The real controller only takes 32-bit accesses, so two 16-bit registers of the
// standard are one here.

#include "sd.h"
#include "timer.h"
#include "task.h"
#include "mmu.h"
#include "uart.h"

#define EMMC1_BASE      0xFE300000UL
#define EMMC2_BASE      0xFE340000UL

// Registers, as offsets
#define BLOCKS          0x04    // Block size, and the number of blocks << 16
#define ARGUMENT        0x08
#define COMMAND         0x0C    // Sends the command. The low half is the transfer mode.
#define RESPONSE        0x10    // Four of them
#define DATA            0x20
#define STATUS          0x24
#define CONTROL0        0x28    // Bus width and power
#define CONTROL1        0x2C    // Clock, timeout and reset
#define INTERRUPT       0x30    // Write a 1 to clear a bit
#define INTERRUPT_MASK  0x34    // Which bits INTERRUPT shows
#define INTERRUPT_ON    0x38    // Which of those interrupt the CPU

#define STATUS_CMD_BUSY     (1u << 0)
#define STATUS_DATA_BUSY    (1u << 1)
#define STATUS_CARD         (1u << 16)

#define CONTROL0_4_BITS     (1u << 1)
#define CONTROL0_POWER_3V3  (0xFu << 8)

#define CONTROL1_CLOCK_ON       (1u << 0)   // Inside the controller
#define CONTROL1_CLOCK_STABLE   (1u << 1)
#define CONTROL1_CLOCK_TO_CARD  (1u << 2)
#define CONTROL1_CLOCK_BITS     0xFFFFu
#define CONTROL1_TIMEOUT_MAX    (0xEu << 16)
#define CONTROL1_RESET_ALL      (1u << 24)
#define CONTROL1_RESET_CMD      (1u << 25)
#define CONTROL1_RESET_DATA     (1u << 26)

#define INT_CMD_DONE    (1u << 0)
#define INT_DATA_DONE   (1u << 1)
#define INT_CAN_WRITE   (1u << 4)
#define INT_CAN_READ    (1u << 5)
#define INT_ERRORS      0xFFFF8000u

// Transfer mode, in the low half of COMMAND
#define MODE_COUNT      (1u << 1)
#define MODE_READ       (1u << 4)
#define MODE_MULTIPLE   (1u << 5)

// What the card answers, and whether data follows
#define ANSWER_NONE     0
#define ANSWER_LONG     ((1u << 16) | (1u << 19))               // 136 bits
#define ANSWER_NO_CHECK (2u << 16)
#define ANSWER_NORMAL   ((2u << 16) | (1u << 19) | (1u << 20))
#define ANSWER_BUSY     ((3u << 16) | (1u << 19) | (1u << 20))  // Then it can be busy
#define WITH_DATA       (1u << 21)

// Commands
#define CMD_RESET           (0u << 24 | ANSWER_NONE)
#define CMD_GET_ID          (2u << 24 | ANSWER_LONG)
#define CMD_GET_ADDRESS     (3u << 24 | ANSWER_NORMAL)
#define CMD_SELECT          (7u << 24 | ANSWER_BUSY)
#define CMD_CHECK_VOLTAGE   (8u << 24 | ANSWER_NORMAL)
#define CMD_GET_SIZE        (9u << 24 | ANSWER_LONG)
#define CMD_STOP            (12u << 24 | ANSWER_BUSY | 3u << 22)    // 3: ends a transfer
#define CMD_GET_STATUS      (13u << 24 | ANSWER_NORMAL)
#define CMD_BLOCK_SIZE      (16u << 24 | ANSWER_NORMAL)
#define CMD_READ            (17u << 24 | ANSWER_NORMAL | WITH_DATA | MODE_READ)
#define CMD_WRITE           (24u << 24 | ANSWER_NORMAL | WITH_DATA)
#define CMD_APP             (55u << 24 | ANSWER_NORMAL)     // Goes before the next two
#define APP_BUS_WIDTH       (6u << 24 | ANSWER_NORMAL)
#define APP_START           (41u << 24 | ANSWER_NO_CHECK)

// Added to CMD_READ or CMD_WRITE, this makes command 18 or 25
#define MORE_SECTORS        ((1u << 24) | MODE_MULTIPLE | MODE_COUNT)

// In the status that a card sends as its normal answer
#define CARD_ERRORS         0x7FF80000u
#define CARD_STATE(status)  ((status) >> 9 & 0xF)
#define STATE_TRANSFER      4       // Ready for the next read or write

#define SLOW_CLOCK      400000      // While we don't know the card yet
#define FAST_CLOCK      25000000    // Every card can do this

#define ATTEMPTS        3

static unsigned long base;          // Of the controller that has the card
static unsigned int clock_rate;     // Of the card
static unsigned int card_address;   // Already shifted, as commands want it
static int counts_sectors;          // Cards up to 2GB want an address in bytes instead
static unsigned int card_sectors;

// ---- Registers ----

static void delay_us(unsigned long us) {
    unsigned long start = timer_get_us();
    while (timer_get_us() - start < us) {}
}

static unsigned int reg_read(unsigned int offset) {
    return *(volatile unsigned int *)(base + offset);
}

static void reg_write(unsigned int offset, unsigned int value) {
    *(volatile unsigned int *)(base + offset) = value;
    // The controller can miss a write that comes less than a few card clocks after
    // the last one. At full speed the CPU isn't fast enough for that.
    if (clock_rate <= SLOW_CLOCK && offset != DATA) delay_us(10);
}

// Wait until (register & mask) == wanted. Returns 0, or -1 after timeout_ms.
static int wait_register(unsigned int offset, unsigned int mask, unsigned int wanted,
                         unsigned int timeout_ms) {
    unsigned long start = timer_get_us();
    while ((reg_read(offset) & mask) != wanted) {
        unsigned long waited = timer_get_us() - start;
        if (waited > timeout_ms * 1000UL) return -1;
        // Most waits are short. For a long one, let others use the core.
        if (waited > 300) task_sleep(1);
    }
    return 0;
}

// Wait for a bit in INTERRUPT and clear it. Returns 0, or -1 after an error.
static int wait_interrupt(unsigned int bit, unsigned int timeout_ms) {
    unsigned long start = timer_get_us();
    while (1) {
        unsigned int set = reg_read(INTERRUPT);
        if (set & INT_ERRORS) return -1;
        if (set & bit) break;
        unsigned long waited = timer_get_us() - start;
        if (waited > timeout_ms * 1000UL) return -1;
        if (waited > 300) task_sleep(1);
    }
    reg_write(INTERRUPT, bit);
    return 0;
}

// ---- Clock ----

// Ask the Pi's firmware how fast the clock of a controller is. This goes through the
// "mailbox": we give it the address of a message, and it writes the answer in there.
static unsigned int get_base_clock(void) {
    #define MAILBOX_BASE 0xFE00B880UL
    volatile unsigned int *const status = (volatile unsigned int *)(MAILBOX_BASE + 0x18);
    volatile unsigned int *const read = (volatile unsigned int *)(MAILBOX_BASE + 0x00);
    volatile unsigned int *const write = (volatile unsigned int *)(MAILBOX_BASE + 0x20);
    const unsigned int full = 1u << 31, empty = 1u << 30, channel = 8;

    // The firmware doesn't see our cache, so nothing else may be in the same line
    static volatile unsigned int message[16] __attribute__((aligned(64)));
    message[0] = sizeof(message);
    message[1] = 0;             // This is a request
    message[2] = 0x00030002;    // Get the rate of a clock
    message[3] = 8;
    message[4] = 0;
    message[5] = base == EMMC2_BASE ? 12 : 1;
    message[6] = 0;
    message[7] = 0;             // End of the list
    cache_clean_range(message, sizeof(message));

    // It uses other addresses for the same memory: these are the ones without a cache
    unsigned int address = (unsigned int)(unsigned long)message | 0xC0000000u | channel;
    unsigned int rate = 0;
    unsigned long start = timer_get_us();
    while ((*status & full) && timer_get_us() - start < 100000) {}
    *write = address;
    while (timer_get_us() - start < 200000) {
        if ((*status & empty) || *read != address) continue;
        cache_clean_range(message, sizeof(message));    // Forget our old copy
        if (message[1] == 0x80000000) rate = message[6];
        break;
    }
    // If it didn't tell, take more than it can be. Too slow for the card is safe.
    return rate ? rate : 250000000;
}

static int set_clock(unsigned int base_clock, unsigned int rate) {
    unsigned int control = reg_read(CONTROL1) & ~(CONTROL1_CLOCK_BITS | CONTROL1_TIMEOUT_MAX);
    reg_write(CONTROL1, control);       // It must be off while we change it

    // The card gets base_clock / (2 * divider), rounded down
    unsigned int divider = (base_clock + 2 * rate - 1) / (2 * rate);
    if (divider > 1023) divider = 1023;
    control |= CONTROL1_TIMEOUT_MAX | (divider & 0xFF) << 8 | (divider >> 8) << 6;
    reg_write(CONTROL1, control | CONTROL1_CLOCK_ON);
    if (wait_register(CONTROL1, CONTROL1_CLOCK_STABLE, CONTROL1_CLOCK_STABLE, 100) != 0)
        return -1;
    reg_write(CONTROL1, control | CONTROL1_CLOCK_ON | CONTROL1_CLOCK_TO_CARD);
    clock_rate = rate;
    delay_us(2000);
    return 0;
}

// ---- Commands ----

// Returns 0, or -1. The answer is in RESPONSE then.
static int command(unsigned int cmd, unsigned int argument) {
    unsigned int busy = STATUS_CMD_BUSY;
    int uses_data = (cmd & WITH_DATA) || (cmd & ANSWER_BUSY) == ANSWER_BUSY;
    if (uses_data && cmd != CMD_STOP) busy |= STATUS_DATA_BUSY;
    if (wait_register(STATUS, busy, 0, 1000) != 0) return -1;

    reg_write(INTERRUPT, 0xFFFFFFFF);
    reg_write(ARGUMENT, argument);
    reg_write(COMMAND, cmd);
    if (wait_interrupt(INT_CMD_DONE, 1000) != 0) return -1;
    // A card that has to finish something first keeps the data line busy
    if ((cmd & ANSWER_BUSY) == ANSWER_BUSY) return wait_interrupt(INT_DATA_DONE, 1000);
    return 0;
}

static int app_command(unsigned int cmd, unsigned int argument) {
    return command(CMD_APP, card_address) == 0 ? command(cmd, argument) : -1;
}

// After an error, the controller needs a reset before the next command
static void reset_lines(void) {
    unsigned int bits = CONTROL1_RESET_CMD | CONTROL1_RESET_DATA;
    reg_write(CONTROL1, reg_read(CONTROL1) | bits);
    wait_register(CONTROL1, bits, 0, 100);
    reg_write(INTERRUPT, 0xFFFFFFFF);
}

// Get the card out of a transfer that went wrong
static void recover(void) {
    reset_lines();
    for (int i = 0; i < 100; i++) {
        if (command(CMD_GET_STATUS, card_address) != 0) {
            reset_lines();
            return;             // Nobody there
        }
        if (CARD_STATE(reg_read(RESPONSE)) == STATE_TRANSFER) return;
        if (command(CMD_STOP, 0) != 0) reset_lines();
        task_sleep(5);
    }
}

// ---- Reading and writing ----

static int transfer(unsigned int cmd, unsigned int sector, unsigned int count,
                    unsigned char *const buffers[]) {
    int reading = (cmd & MODE_READ) != 0;
    if (count > 1) cmd += MORE_SECTORS;
    reg_write(BLOCKS, count << 16 | SD_SECTOR);
    if (command(cmd, counts_sectors ? sector : sector * SD_SECTOR) != 0) return -1;
    if (reg_read(RESPONSE) & CARD_ERRORS) return -1;

    for (unsigned int i = 0; i < count; i++) {
        if (wait_interrupt(reading ? INT_CAN_READ : INT_CAN_WRITE, 1000) != 0) return -1;
        unsigned int *words = (unsigned int *)buffers[i];
        for (int w = 0; w < SD_SECTOR / 4; w++) {
            if (reading) words[w] = reg_read(DATA);
            else         reg_write(DATA, words[w]);
        }
    }
    if (wait_interrupt(INT_DATA_DONE, 1000) != 0) return -1;

    // The controller could send this one itself, but on the Pi 4 not after reading
    if (count > 1) {
        if (command(CMD_STOP, 0) != 0) return -1;
        if (!reading && (reg_read(RESPONSE) & CARD_ERRORS)) return -1;
    }
    if (reading) return 0;

    // The card only tells now if it could save the data
    unsigned long start = timer_get_us();
    while (1) {
        if (command(CMD_GET_STATUS, card_address) != 0) return -1;
        unsigned int status = reg_read(RESPONSE);
        if (status & CARD_ERRORS) return -1;
        if (CARD_STATE(status) == STATE_TRANSFER) return 0;
        if (timer_get_us() - start > 1000000) return -1;
        task_sleep(1);
    }
}

static int try_transfer(unsigned int cmd, unsigned int sector, unsigned int count,
                        unsigned char *const buffers[]) {
    if (count == 0 || sector >= card_sectors || count > card_sectors - sector) return -1;
    for (int i = 0; i < ATTEMPTS; i++) {
        if (transfer(cmd, sector, count, buffers) == 0) return 0;
        recover();
    }
    return -1;
}

int sd_read(unsigned int sector, unsigned int count, unsigned char *const buffers[]) {
    return try_transfer(CMD_READ, sector, count, buffers);
}

int sd_write(unsigned int sector, unsigned int count, unsigned char *const buffers[]) {
    return try_transfer(CMD_WRITE, sector, count, buffers);
}

unsigned int sd_sectors(void) {
    return card_sectors;
}

// ---- Setup ----

// From the card's "CSD" register. The controller leaves out its last 8 bits, so all
// positions are 8 lower than in the SD standard.
static unsigned int parse_size(void) {
    unsigned int r1 = reg_read(RESPONSE + 4);
    unsigned int r2 = reg_read(RESPONSE + 8);
    unsigned int r3 = reg_read(RESPONSE + 12);
    if ((r3 >> 22 & 3) == 1)            // Over 2GB: in units of 512KB
        return ((r1 >> 8 & 0x3FFFFF) + 1) * 1024;
    if ((r3 >> 22 & 3) != 0) return 0;  // Over 2TB, which didn't exist for FAT32
    unsigned int size = (r2 & 3) << 10 | r1 >> 22;
    unsigned int shift = (r1 >> 7 & 7) + 2 + (r2 >> 8 & 0xF);
    return shift < 9 ? 0 : (size + 1) << (shift - 9);
}

static int start_card(unsigned long controller) {
    base = controller;
    clock_rate = 0;
    card_address = 0;

    reg_write(CONTROL1, CONTROL1_RESET_ALL);
    if (wait_register(CONTROL1, CONTROL1_RESET_ALL, 0, 100) != 0) return -1;
    reg_write(CONTROL0, CONTROL0_POWER_3V3);
    delay_us(5000);
    if (wait_register(STATUS, STATUS_CARD, STATUS_CARD, 50) != 0) return -1;

    unsigned int base_clock = get_base_clock();
    if (set_clock(base_clock, SLOW_CLOCK) != 0) return -1;
    reg_write(INTERRUPT_ON, 0);
    reg_write(INTERRUPT_MASK, 0xFFFFFFFF);

    if (command(CMD_RESET, 0) != 0) return -1;
    // Cards from before 2006 don't know this one
    int is_new = command(CMD_CHECK_VOLTAGE, 0x1AA) == 0;
    if (is_new && (reg_read(RESPONSE) & 0xFFF) != 0x1AA) return -1;
    if (!is_new) reset_lines();

    // Repeat this until the card has started, which can take a second. Bit 30: we
    // know about cards over 2GB. The rest is 3.2V to 3.4V.
    unsigned long start = timer_get_us();
    unsigned int answer;
    do {
        if (timer_get_us() - start > 1500000) return -1;
        if (app_command(APP_START, (is_new ? 1u << 30 : 0) | 0x00300000) != 0) return -1;
        answer = reg_read(RESPONSE);
        if (!(answer >> 31)) task_sleep(10);
    } while (!(answer >> 31));
    counts_sectors = answer >> 30 & 1;

    if (command(CMD_GET_ID, 0) != 0) return -1;
    if (command(CMD_GET_ADDRESS, 0) != 0) return -1;
    card_address = reg_read(RESPONSE) & 0xFFFF0000;
    if (command(CMD_GET_SIZE, card_address) != 0) return -1;
    card_sectors = parse_size();
    if (command(CMD_SELECT, card_address) != 0) return -1;

    if (command(CMD_BLOCK_SIZE, SD_SECTOR) != 0) return -1;
    if (app_command(APP_BUS_WIDTH, 2) != 0) return -1;
    reg_write(CONTROL0, reg_read(CONTROL0) | CONTROL0_4_BITS);
    return set_clock(base_clock, FAST_CLOCK);
}

int sd_init(void) {
    if (start_card(EMMC2_BASE) == 0) return 0;
    if (start_card(EMMC1_BASE) == 0) return 0;
    card_sectors = 0;
    return -1;
}
