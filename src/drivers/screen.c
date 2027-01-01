// screen.c - The screen on the HDMI port (see screen.h)
//
// The firmware gives us a "framebuffer": memory with one 32-bit number for each pixel,
// 0x00RRGGBB. It sends that to the HDMI port all the time, so writing there is all it takes.
//
// Text takes two steps, because drawing is slow and uart_putc() is used with interrupts off:
//   1. screen_putc() only changes `cells`, which has a character and its colors for each
//      place on the screen.
//   2. A kernel task looks 50 times per second if something has changed, and draws the cells
//      that look different from before. If a program prints 1000 lines in that time,
//      only the last ones are drawn.
//
// The task isn't in task_pool, so ps doesn't show it and nobody can kill it.

#include "screen.h"
#include "font.h"
#include "mailbox.h"
#include "smp.h"
#include "sync.h"
#include "task.h"
#include "uart.h"
#include "vm.h"

// What we ask for. The firmware scales it to the size of the display.
#define WIDTH           1280
#define HEIGHT          720

#define MAX_COLUMNS     (WIDTH / FONT_WIDTH)
#define MAX_ROWS        (HEIGHT / FONT_HEIGHT)
#define REDRAW_MS       20

static struct {
    unsigned char *pixels;      // 0 if there is no screen
    unsigned int width, height;
    unsigned int pitch;         // Bytes from one line to the next
    int swapped;                // Red and blue are the other way around
} screen;

// A bus address is the graphics processor's own for the same memory
#define BUS_TO_ARM(address) ((address) & 0x3FFFFFFFu)

// ---- Text ----

// A cell has the character in bits 0-7, its color in 8-11 and the background in 12-15
#define CELL(c, fg, bg) ((unsigned short)((c) | (fg) << 8 | (bg) << 12))
#define GRAY            7
#define BLACK           0
#define BRIGHT          8       // Added to a color

static const unsigned int colors[16] = {
    0x000000, 0xCC3333, 0x33AA33, 0xBB8822, 0x4477DD, 0xAA55BB, 0x22AAAA, 0xCCCCCC,
    0x777777, 0xFF6666, 0x66DD66, 0xFFDD55, 0x77AAFF, 0xEE88FF, 0x66DDDD, 0xFFFFFF,
};

// Protected by uart_lock()
static struct {
    // Aligned, so that it can be copied 8 bytes at a time
    unsigned short cells[MAX_ROWS][MAX_COLUMNS] __attribute__((aligned(8)));
    int columns, rows;
    int top;                    // Row of cells that is the first on the screen. The others
                                // follow, and go on at 0. So scrolling copies nothing.
    int column, row;            // The cursor. column == columns after the last one of a row:
                                // only the next character starts a new row.
    int fg, bg, bright, inverse;
    enum { NORMAL, ESCAPE, SEQUENCE } state;
    int numbers[4], count;      // In an escape sequence
    int is_private;             // It started with a '?', such as the one that hides the cursor
} text;

static volatile unsigned int changes;   // Goes up when the text or the cursor changes

static unsigned short *text_row(int row) {
    return text.cells[(text.top + row) % text.rows];
}

// Empty cells get the background color that is in use, as in other terminals
static void clear_cells(int row, int from, int to) {
    unsigned short *cells = text_row(row);
    for (int i = from; i < to; i++)
        cells[i] = CELL(' ', GRAY, text.bg);
}

static void next_row(void) {
    if (text.row < text.rows - 1) {
        text.row++;
        return;
    }
    text.top = (text.top + 1) % text.rows;
    clear_cells(text.row, 0, text.columns);
}

static int limit(int value, int min, int max) {
    return value < min ? min : value > max ? max : value;
}

static void set_color(int n) {
    if (n == 0) {
        text.fg = GRAY;
        text.bg = BLACK;
        text.bright = text.inverse = 0;
    }
    else if (n == 1)                text.bright = 1;
    else if (n == 22)               text.bright = 0;
    else if (n == 7)                text.inverse = 1;
    else if (n == 27)               text.inverse = 0;
    else if (n >= 30 && n <= 37)    text.fg = n - 30;
    else if (n == 39)               text.fg = GRAY;
    else if (n >= 40 && n <= 47)    text.bg = n - 40;
    else if (n == 49)               text.bg = BLACK;
    else if (n >= 90 && n <= 97)    text.fg = n - 90 + BRIGHT;
    else if (n >= 100 && n <= 107)  text.bg = n - 100 + BRIGHT;
}

// The end of an escape sequence: ESC [ numbers command. A number that is left out is 0.
static void run_sequence(unsigned char command) {
    int last_column = text.columns - 1;
    int column = text.column < last_column ? text.column : last_column;
    int first = text.numbers[0];
    int steps = first ? first : 1;

    switch (command) {
        case 'A': text.row = limit(text.row - steps, 0, text.rows - 1); break;
        case 'B': text.row = limit(text.row + steps, 0, text.rows - 1); break;
        case 'C': text.column = limit(column + steps, 0, last_column); break;
        case 'D': text.column = limit(column - steps, 0, last_column); break;
        case 'H':
        case 'f':
            text.row = limit(first - 1, 0, text.rows - 1);
            text.column = limit(text.numbers[1] - 1, 0, last_column);
            break;
        case 'J':       // Clear the screen: 0 = from the cursor, 1 = up to it, 2 = all
            for (int row = 0; row < text.rows; row++)
                if (first >= 2 || (first == 0 && row > text.row) || (first == 1 && row < text.row))
                    clear_cells(row, 0, text.columns);
            if (first >= 2) break;
            // Fall through
        case 'K':       // The same in the cursor's row
            clear_cells(text.row, first == 0 ? column : 0, first == 1 ? column + 1 : text.columns);
            break;
        case 'm':
            for (int i = 0; i < text.count; i++) set_color(text.numbers[i]);
            break;
    }
}

static void put_text(unsigned char c) {
    if (text.state == ESCAPE) {
        text.state = c == '[' ? SEQUENCE : NORMAL;
        for (int i = 0; i < 4; i++) text.numbers[i] = 0;
        text.count = 1;
        text.is_private = 0;
        return;
    }
    if (text.state == SEQUENCE && c >= 32) {
        int *number = &text.numbers[text.count - 1];
        if (c >= '0' && c <= '9') {
            if (*number < 1000) *number = *number * 10 + (c - '0');
        } else if (c == ';') {
            if (text.count < 4) text.count++;
        } else if (c < 64) {
            text.is_private = 1;
        } else {
            if (!text.is_private) run_sequence(c);
            text.state = NORMAL;
        }
        return;
    }

    switch (c) {
        case 27:   text.state = ESCAPE; return;
        case '\n': next_row(); return;      // Whoever prints this also prints '\r'
        case '\r': text.column = 0; return;
        case '\b':
            if (text.column == text.columns) text.column--;
            if (text.column > 0) text.column--;
            return;
        case '\t':
            text.column = limit((text.column / 8 + 1) * 8, 0, text.columns - 1);
            return;
    }
    // A character that isn't ASCII has several bytes (UTF-8). All but the first are
    // between 0x80 and 0xBF, so each of them gives one box.
    if (c < 32 || c == 127 || (c >= 0x80 && c < 0xC0)) return;
    if (c > 127) c = FONT_OTHER;

    if (text.column == text.columns) {
        text.column = 0;
        next_row();
    }
    int fg = text.bright ? text.fg | BRIGHT : text.fg;
    text_row(text.row)[text.column++] = text.inverse ? CELL(c, text.bg, fg) : CELL(c, fg, text.bg);
}

// ---- Drawing ----

// Protects the pixels, `owner` while it gets a new value, and what draw_text() remembers
static mutex_t draw_mutex = MUTEX_INIT;

// The process whose pictures the screen shows, or 0 for the text. A process can end at any
// moment, in the scheduler, which can't wait for a mutex. So these have a lock of their own.
static spinlock_t owner_lock = SPINLOCK_INIT;
static unsigned int owner;
static int redraw = 1;          // Something else was on the screen, so draw every cell

static int task_started;

static unsigned int to_screen_color(unsigned int color) {
    // The highest byte must be 0. It would say how transparent the pixel is.
    if (!screen.swapped) return color & 0xFFFFFF;
    return (color & 0xFF) << 16 | (color & 0xFF00) | (color >> 16 & 0xFF);
}

static unsigned int *pixel_row(unsigned int y) {
    return (unsigned int *)(screen.pixels + (unsigned long)y * screen.pitch);
}

static void draw_cell(int row, int column, unsigned short cell) {
    const unsigned char *shape = font[(cell & 0xFF) - FONT_FIRST];
    unsigned int fg = to_screen_color(colors[cell >> 8 & 15]);
    unsigned int bg = to_screen_color(colors[cell >> 12]);
    for (int y = 0; y < FONT_HEIGHT; y++) {
        unsigned int *pixel = pixel_row(row * FONT_HEIGHT + y) + column * FONT_WIDTH;
        for (int x = 0; x < FONT_WIDTH; x++)
            pixel[x] = shape[y] & (0x80 >> x) ? fg : bg;
    }
}

// Draw the cells that have changed
static void draw_text(int all) {
    // What the screen should look like, and what it does look like
    static unsigned short wanted[MAX_ROWS][MAX_COLUMNS] __attribute__((aligned(8)));
    static unsigned short drawn[MAX_ROWS][MAX_COLUMNS];

    // Copy it first, so that printing only has to wait for that and not for the drawing
    uart_lock();
    for (int row = 0; row < text.rows; row++) {
        const unsigned long *from = (const unsigned long *)text_row(row);
        unsigned long *to = (unsigned long *)wanted[row];
        for (unsigned int i = 0; i < sizeof(wanted[0]) / sizeof(*to); i++)
            to[i] = from[i];
    }
    int column = text.column < text.columns ? text.column : text.columns - 1;
    unsigned short *cursor = &wanted[text.row][column];
    uart_unlock();
    *cursor = CELL(*cursor & 0xFF, *cursor >> 12, *cursor >> 8 & 15);

    if (all)        // Also what is not in any cell
        for (unsigned int y = 0; y < screen.height; y++)
            for (unsigned int x = 0; x < screen.width; x++)
                pixel_row(y)[x] = 0;

    for (int row = 0; row < text.rows; row++)
        for (int i = 0; i < text.columns; i++)
            if (all || drawn[row][i] != wanted[row][i]) {
                drawn[row][i] = wanted[row][i];
                draw_cell(row, i, wanted[row][i]);
            }
}

static void screen_loop(void) {
    unsigned int seen = changes - 1;
    while (1) {
        if (changes != seen || redraw) {
            mutex_lock(&draw_mutex);
            unsigned long flags = spin_lock_irqsave(&owner_lock);
            int ours = owner == 0;
            int all = redraw;
            if (ours) redraw = 0;
            spin_unlock_irqrestore(&owner_lock, flags);
            if (ours) {
                seen = changes;     // Before looking at the text, or we could miss one
                asm volatile("dmb ish" ::: "memory");
                draw_text(all);
            }
            mutex_unlock(&draw_mutex);
        }
        task_sleep(REDRAW_MS);
    }
}

void screen_start_task(void) {
    static task_t task;
    if (!screen.pixels) return;
    uart_lock();
    task_started = 1;
    uart_unlock();
    task_start_service(&task, screen_loop, "screen");
}

void screen_putc(unsigned char c) {
    if (!screen.pixels) return;
    put_text(c);
    changes++;
    if (c == '\n' && !task_started) {
        draw_text(redraw);
        redraw = 0;
    }
}

void screen_show_fatal(void) {
    if (!screen.pixels) return;
    // The core that has the mutex may be the one that halts, so don't wait for it. If
    // another core is drawing now, the screen task repairs that.
    owner = 0;
    draw_text(1);
    redraw = 1;
}

// ---- For programs ----

int screen_get_info(screen_info_t *info) {
    if (!screen.pixels) return ERR_SCREEN;
    info->width = screen.width;
    info->height = screen.height;
    info->columns = text.columns;
    info->rows = text.rows;
    return 0;
}

int screen_draw(const screen_area_t *area) {
    if (!screen.pixels) return ERR_SCREEN;
    if (area->width > screen.width || area->x > screen.width - area->width ||
        area->height > screen.height || area->y > screen.height - area->height)
        return ERR_ARGUMENT;

    // If we are killed while we have the mutex, we die when we unlock it
    mutex_lock(&draw_mutex);
    unsigned long flags = spin_lock_irqsave(&owner_lock);
    owner = get_current_task()->id;
    redraw = 1;             // When we are done
    spin_unlock_irqrestore(&owner_lock, flags);

    int error = 0;
    for (unsigned int y = 0; y < area->height && !error; y++) {
        unsigned int *to = pixel_row(area->y + y) + area->x;
        unsigned long from = (unsigned long)area->pixels + (unsigned long)y * area->stride * 4;
        for (unsigned int done = 0; done < area->width && !error; ) {
            static unsigned int piece[WIDTH];
            unsigned int n = area->width - done < WIDTH ? area->width - done : WIDTH;
            error = vm_copy_from_user(piece, from + done * 4UL, n * 4UL);
            for (unsigned int i = 0; i < n && !error; i++)
                to[done + i] = to_screen_color(piece[i]);
            done += n;
        }
    }
    mutex_unlock(&draw_mutex);
    return error;
}

void screen_release(unsigned int task_id) {
    unsigned long flags = spin_lock_irqsave(&owner_lock);
    if (owner == task_id) owner = 0;
    spin_unlock_irqrestore(&owner_lock, flags);
}

// ---- Start ----

unsigned long screen_memory(unsigned long *start) {
    *start = (unsigned long)screen.pixels;
    return screen.pixels ? (unsigned long)screen.height * screen.pitch : 0;
}

void screen_init(void) {
    // All in one message, because the firmware only looks at the whole when it gets to
    // MAILBOX_SCREEN_MEMORY. Each has the question, the size of its numbers in bytes, 0, and
    // the numbers. Static, because the compiler would copy it to the stack with memcpy().
    static unsigned int tags[] = {
        MAILBOX_SCREEN_SIZE,         8, 0, WIDTH, HEIGHT,
        MAILBOX_SCREEN_VIRTUAL_SIZE, 8, 0, WIDTH, HEIGHT,
        MAILBOX_SCREEN_OFFSET,       8, 0, 0, 0,
        MAILBOX_SCREEN_DEPTH,        4, 0, 32,
        MAILBOX_SCREEN_COLOR_ORDER,  4, 0, 0,       // 0 makes a pixel 0x00RRGGBB
        MAILBOX_SCREEN_MEMORY,       8, 0, 4096, 0, // Aligned to 4096 bytes
        MAILBOX_SCREEN_PITCH,        4, 0, 0,
    };
    if (mailbox_send(tags, sizeof(tags) / sizeof(tags[0])) != 0) return;
    unsigned int width = tags[8], height = tags[9], depth = tags[18], order = tags[22];
    unsigned int memory = BUS_TO_ARM(tags[26]), size = tags[27], pitch = tags[31];
    if (memory == 0 || depth != 32 || width < FONT_WIDTH || height < FONT_HEIGHT ||
        pitch < width * 4 || (unsigned long)pitch * height > size)
        return;

    screen.width = width;
    screen.height = height;
    screen.pitch = pitch;
    screen.swapped = order != 0;
    text.columns = limit(width / FONT_WIDTH, 1, MAX_COLUMNS);
    text.rows = limit(height / FONT_HEIGHT, 1, MAX_ROWS);
    set_color(0);
    for (int row = 0; row < text.rows; row++)
        clear_cells(row, 0, text.columns);
    screen.pixels = (unsigned char *)(unsigned long)memory;
}
