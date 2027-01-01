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

// A cell has the character in bits 0-7, the number of its color in 8-15, that of the
// background in 16-23, and UNDERLINE
#define CELL(c, fg, bg) ((unsigned int)(c) | (unsigned int)(fg) << 8 | (unsigned int)(bg) << 16)
#define UNDERLINE       (1u << 24)
#define GRAY            7
#define BLACK           0
#define BRIGHT          8       // Added to one of the first 8 colors

#define MAX_NUMBERS     16      // In an escape sequence

// What programs see as the screen. There are two: a program such as an editor uses the second
// one, and when it ends, the first one is still as it was.
typedef struct {
    // Aligned, so that it can be copied 8 bytes at a time
    unsigned int cells[MAX_ROWS][MAX_COLUMNS] __attribute__((aligned(8)));
    unsigned char order[MAX_ROWS];      // Which row of cells is where on the screen. So
                                        // scrolling only has to change this.
    struct {                            // For ESC 7 and ESC 8
        int column, row, fg, bg, bright, inverse, underline;
    } saved;
} page_t;

// Protected by uart_lock()
static struct {
    page_t pages[2], *page;
    int columns, rows;          // Of this page. The second one can be smaller than the screen:
                                // see screen_enter_second_page().
    int all_columns, all_rows;  // Of the screen
    int first, last;            // The rows that scroll. Normally all.
    int column, row;            // The cursor. column == columns after the last one of a row:
                                // only the next character starts a new row.
    int cursor_hidden;
    int fg, bg, bright, inverse, underline;
    enum { NORMAL, ESCAPE, SEQUENCE, STRING, SKIP_ONE } state;
    int numbers[MAX_NUMBERS], count;    // In an escape sequence
    unsigned int joined;        // Bit i: number i came after a ':', so it belongs to the one before
    unsigned char mark;         // What it started with, such as the '?' in ESC [ ? 25 h
    int unknown;                // It has something in it that we don't know
    unsigned int code;          // A character of several bytes (UTF-8), as far as we have it
    int code_left;              // How many bytes still have to come
    unsigned int last_code;     // To repeat it
} text;

static volatile unsigned int changes;   // Goes up when the text or the cursor changes

static unsigned int *text_row(int row) {
    return text.page->cells[text.page->order[row]];
}

// Empty cells get the background color that is in use, as in other terminals
static void clear_cells(int row, int from, int to) {
    unsigned int *cells = text_row(row);
    for (int i = from; i < to; i++)
        cells[i] = CELL(' ', GRAY, text.bg);
}

static int limit(int value, int min, int max) {
    return value < min ? min : value > max ? max : value;
}

// Move the rows from first to last up by n, or down if n is below 0. Empty ones come in.
static void scroll(int first, int last, int n) {
    int size = last - first + 1;
    n = limit(n, -size, size);
    unsigned char old[MAX_ROWS];
    for (int i = 0; i < size; i++) old[i] = text.page->order[first + i];
    for (int i = 0; i < size; i++) text.page->order[first + i] = old[(i + n + size) % size];
    for (int i = 0; i < size; i++)
        if (i + n < 0 || i + n >= size) clear_cells(first + i, 0, text.columns);
}

static void next_row(void) {
    if (text.row == text.last) scroll(text.first, text.last, 1);
    else if (text.row < text.rows - 1) text.row++;
}

// Move the rest of the cursor's row to the right by n, or to the left if n is below 0
static void shift_row(int column, int n) {
    unsigned int *cells = text_row(text.row);
    int size = text.columns - column;
    n = limit(n, -size, size);
    if (n >= 0) {
        for (int i = text.columns - 1; i >= column + n; i--) cells[i] = cells[i - n];
        clear_cells(text.row, column, column + n);
    } else {
        for (int i = column; i < text.columns + n; i++) cells[i] = cells[i - n];
        clear_cells(text.row, text.columns + n, text.columns);
    }
}

static void normal_colors(void) {
    text.fg = GRAY;
    text.bg = BLACK;
    text.bright = text.inverse = text.underline = 0;
}

static void save_cursor(void) {
    page_t *page = text.page;
    page->saved.column = text.column;
    page->saved.row = text.row;
    page->saved.fg = text.fg;
    page->saved.bg = text.bg;
    page->saved.bright = text.bright;
    page->saved.inverse = text.inverse;
    page->saved.underline = text.underline;
}

static void restore_cursor(void) {
    const page_t *page = text.page;
    text.column = limit(page->saved.column, 0, text.columns);
    text.row = limit(page->saved.row, 0, text.rows - 1);
    text.fg = page->saved.fg;
    text.bg = page->saved.bg;
    text.bright = page->saved.bright;
    text.inverse = page->saved.inverse;
    text.underline = page->saved.underline;
}

static void use_page(int number, int rows, int columns) {
    text.page = &text.pages[number];
    text.rows = rows;
    text.columns = columns;
    text.first = 0;
    text.last = rows - 1;
    text.row = limit(text.row, 0, rows - 1);
    text.column = limit(text.column, 0, columns - 1);
}

// Everything goes to the serial port too. If the terminal there is smaller, the program can only
// use that part, and here it must scroll at the same row. The program says how big that is,
// with the text_size system call.
static void enter_second_page(void) {
    int rows = text.all_rows, columns = text.all_columns;
    task_t *task = get_current_task();
    if (task && task->text_rows) {
        rows = limit(task->text_rows, 1, rows);
        columns = limit(task->text_columns, 1, columns);
    }
    // All of it, also what the program can't use
    use_page(1, text.all_rows, text.all_columns);
    for (int row = 0; row < text.rows; row++) clear_cells(row, 0, text.columns);
    use_page(1, rows, columns);
}

// Modes that a program turns on or off: ESC [ ? number h, or l
static void set_mode(int mode, int on) {
    int second = text.page == &text.pages[1];
    switch (mode) {
        case 25:
            text.cursor_hidden = !on;
            break;
        case 1049:      // This one also saves the cursor
            if (on && !second) save_cursor();
            // Fall through
        case 47:
        case 1047:
            if (on && !second) enter_second_page();
            if (!on && second) use_page(0, text.all_rows, text.all_columns);
            if (!on && mode == 1049) restore_cursor();
            break;
    }
}

// The closest one of the 6 x 6 x 6 colors that start at number 16
static int closest_color(int red, int green, int blue) {
    int parts[3] = { red, green, blue }, color = 0;
    for (int i = 0; i < 3; i++) {
        int part = limit(parts[i], 0, 255);
        // They are 0, 95, 135, 175, 215 and 255
        color = color * 6 + (part < 48 ? 0 : part < 115 ? 1 : (part - 35) / 40);
    }
    return 16 + color;
}

// Numbers from i on say 5 and one of 256 colors, or 2 and red, green and blue. Returns the
// color, or -1, and moves i to the last one.
static int read_color(int *i) {
    const int *n = text.numbers;
    int left = text.count - *i - 1;
    if (left >= 2 && n[*i + 1] == 5) {
        *i += 2;
        return n[*i] < 256 ? n[*i] : -1;
    }
    if (left >= 4 && n[*i + 1] == 2) {
        // With ':', there can be one more number before red
        if (left >= 5 && (text.joined >> (*i + 5) & 1)) ++*i;
        *i += 4;
        return closest_color(n[*i - 2], n[*i - 1], n[*i]);
    }
    *i = text.count;
    return -1;
}

// ESC [ numbers m
static void set_colors(void) {
    for (int i = 0; i < text.count; i++) {
        int n = text.numbers[i];
        if (n == 38 || n == 48 || n == 58) {    // 58 is the color of the underline
            int color = read_color(&i);
            if (color >= 0 && n == 38) text.fg = color;
            if (color >= 0 && n == 48) text.bg = color;
            continue;
        }
        if (n == 4) {                           // 4:0 is none, 4:3 is a wave
            text.underline = 1;
            while (i + 1 < text.count && (text.joined >> (i + 1) & 1))
                text.underline = text.numbers[++i] != 0;
            continue;
        }
        if (n == 0)                     normal_colors();
        else if (n == 1)                text.bright = 1;
        else if (n == 22)               text.bright = 0;
        else if (n == 24)               text.underline = 0;
        else if (n == 7)                text.inverse = 1;
        else if (n == 27)               text.inverse = 0;
        else if (n >= 30 && n <= 37)    text.fg = n - 30;
        else if (n == 39)               text.fg = GRAY;
        else if (n >= 40 && n <= 47)    text.bg = n - 40;
        else if (n == 49)               text.bg = BLACK;
        else if (n >= 90 && n <= 97)    text.fg = n - 90 + BRIGHT;
        else if (n >= 100 && n <= 107)  text.bg = n - 100 + BRIGHT;
    }
}

static void put_code(unsigned int code);

// The end of an escape sequence: ESC [ numbers command. A number that is left out is 0.
static void run_sequence(unsigned char command) {
    int last_column = text.columns - 1;
    int column = limit(text.column, 0, last_column);
    int first = text.numbers[0], second = text.numbers[1];
    int steps = first ? first : 1;
    int scrolls = text.row >= text.first && text.row <= text.last;
    if (command == 'A' || command == 'B' || command == 'd' || command == 'X')
        text.column = column;           // No new row any more

    switch (command) {
        case 'E':
        case 'F':
            text.column = column = 0;
            // Fall through
        case 'A':
        case 'B':
            if (command == 'A' || command == 'F') steps = -steps;
            text.row = limit(text.row + steps, steps < 0 && text.row >= text.first ? text.first : 0,
                             steps > 0 && text.row <= text.last ? text.last : text.rows - 1);
            break;
        case 'C': text.column = limit(column + steps, 0, last_column); break;
        case 'D': text.column = limit(column - steps, 0, last_column); break;
        case 'G':
        case '`': text.column = limit(first - 1, 0, last_column); break;
        case 'd': text.row = limit(first - 1, 0, text.rows - 1); break;
        case 'H':
        case 'f':
            text.row = limit(first - 1, 0, text.rows - 1);
            text.column = limit(second - 1, 0, last_column);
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
        case 'X': clear_cells(text.row, column, limit(column + steps, 0, text.columns)); break;
        case '@': shift_row(column, steps); break;
        case 'P': shift_row(column, -steps); break;
        case 'L': if (scrolls) { scroll(text.row, text.last, -steps); text.column = 0; } break;
        case 'M': if (scrolls) { scroll(text.row, text.last, steps); text.column = 0; } break;
        case 'S': scroll(text.first, text.last, steps); break;
        case 'T': scroll(text.first, text.last, -steps); break;
        case 'b':
            for (steps = limit(steps, 0, text.columns); steps > 0 && text.last_code; steps--)
                put_code(text.last_code);
            break;
        case 'r':       // Which rows scroll
            first = limit(first, 1, text.rows) - 1;
            second = (second ? limit(second, 1, text.rows) : text.rows) - 1;
            if (first >= second) break;
            text.first = first;
            text.last = second;
            text.row = text.column = 0;
            break;
        case 's': save_cursor(); break;
        case 'u': restore_cursor(); break;
        case 'm': set_colors(); break;
    }
}

// The character after ESC
static void run_escape(unsigned char c) {
    text.state = NORMAL;
    switch (c) {
        case '[':
            text.state = SEQUENCE;
            for (int i = 0; i < MAX_NUMBERS; i++) text.numbers[i] = 0;
            text.count = 1;
            text.joined = 0;
            text.mark = 0;
            text.unknown = 0;
            break;
        case ']':       // Such as the title of a window. It goes on until ESC \ or Ctrl+G.
        case 'P':
        case 'X':
        case '^':
        case '_': text.state = STRING; break;
        case '(':       // Which alphabet. The next character says it.
        case ')':
        case '*':
        case '+':
        case '#':
        case '%':
        case ' ': text.state = SKIP_ONE; break;
        case '7': save_cursor(); break;
        case '8': restore_cursor(); break;
        case 'E': text.column = 0; // And then:
        case 'D': next_row(); break;
        case 'M':
            if (text.row == text.first) scroll(text.first, text.last, -1);
            else if (text.row > 0) text.row--;
            break;
        case 'c':       // As after power-on
            use_page(0, text.all_rows, text.all_columns);
            normal_colors();
            for (int row = 0; row < text.rows; row++) clear_cells(row, 0, text.columns);
            text.row = text.column = text.cursor_hidden = 0;
            break;
    }
}

static void add_to_sequence(unsigned char c) {
    int *number = &text.numbers[text.count - 1];
    if (c >= '0' && c <= '9') {
        if (*number < 10000) *number = *number * 10 + (c - '0');
    } else if (c == ';' || c == ':') {
        if (text.count == MAX_NUMBERS) { text.unknown = 1; return; }
        if (c == ':') text.joined |= 1u << text.count;
        text.count++;
    } else if (c >= '<' && c <= '?') {
        text.mark = c;
    } else if (c < 64) {
        text.unknown = 1;
    } else {
        text.state = NORMAL;
        if (text.unknown) return;
        if (!text.mark) run_sequence(c);
        else if (text.mark == '?' && (c == 'h' || c == 'l'))
            for (int i = 0; i < text.count; i++) set_mode(text.numbers[i], c == 'h');
    }
}

// How many cells other terminals use for a character: 0, 1 or 2. Programs count on that, so
// without it, what comes after would be in the wrong place.
static int code_width(unsigned int code) {
    static const struct { unsigned int first, last; int width; } ranges[] = {
        { 0x300, 0x36F, 0 }, { 0x1100, 0x115F, 2 }, { 0x200B, 0x200F, 0 }, { 0x20D0, 0x20FF, 0 },
        { 0x2E80, 0x303E, 2 }, { 0x3041, 0xA4CF, 2 }, { 0xAC00, 0xD7A3, 2 }, { 0xF900, 0xFAFF, 2 },
        { 0xFE00, 0xFE0F, 0 }, { 0xFE30, 0xFE6F, 2 }, { 0xFF01, 0xFF60, 2 }, { 0xFFE0, 0xFFE6, 2 },
        { 0x1F300, 0x1F64F, 2 }, { 0x1F680, 0x1F6FF, 2 }, { 0x1F900, 0x1F9FF, 2 },
        { 0x20000, 0x3FFFD, 2 },
    };
    for (unsigned int i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
        if (code >= ranges[i].first && code <= ranges[i].last) return ranges[i].width;
    return 1;
}

// The font only has ASCII. For some others, there is something that looks like it.
static unsigned char similar(unsigned int code) {
    if (code < 127) return code;
    if (code == 0xA0) return ' ';
    if (code == 0x2018 || code == 0x2019) return '\'';
    if (code == 0x201C || code == 0x201D) return '"';
    if (code >= 0x2010 && code <= 0x2015) return '-';
    if (code >= 0x2500 && code <= 0x257F) {     // Lines and corners
        if (code <= 0x2501 || code == 0x2550) return '-';
        if (code <= 0x2503 || code == 0x2551) return '|';
        return '+';
    }
    return FONT_OTHER;
}

static void put_code(unsigned int code) {
    int width = code_width(code);
    if (width == 0) return;
    if (text.column + width > text.columns) {
        text.column = 0;
        next_row();
    }
    unsigned char c = similar(code);
    int fg = text.bright && text.fg < 8 ? text.fg + BRIGHT : text.fg;
    unsigned int cell = text.inverse ? CELL(c, text.bg, fg) : CELL(c, fg, text.bg);
    if (text.underline) cell |= UNDERLINE;
    unsigned int *cells = text_row(text.row);
    while (width-- > 0 && text.column < text.columns) cells[text.column++] = cell;
    text.last_code = code;
}

static void put_text(unsigned char c) {
    if (text.code_left > 0) {
        if (c >= 0x80 && c < 0xC0) {
            text.code = text.code << 6 | (c & 0x3F);
            if (--text.code_left == 0) put_code(text.code);
            return;
        }
        text.code_left = 0;             // The rest of it is missing
        put_code(0xFFFD);
    }
    // These two also end whatever came before
    if (c == 27) { text.state = ESCAPE; return; }
    if (c == 24) { text.state = NORMAL; return; }
    if (text.state == STRING) {
        if (c == 7) text.state = NORMAL;
        return;
    }
    if (text.state != NORMAL && c >= 32) {
        if (text.state == ESCAPE)        run_escape(c);
        else if (text.state == SEQUENCE) add_to_sequence(c);
        else                             text.state = NORMAL;
        return;
    }

    switch (c) {
        case '\n':
        case 11:
        case 12:   next_row(); return;  // Whoever prints this also prints '\r'
        case '\r': text.column = 0; return;
        case '\b':
            if (text.column == text.columns) text.column--;
            if (text.column > 0) text.column--;
            return;
        case '\t':
            text.column = limit((text.column / 8 + 1) * 8, 0, text.columns - 1);
            return;
    }
    if (c < 32 || c == 127 || (c >= 0x80 && c < 0xC0)) return;
    if (c < 127) {
        put_code(c);
    } else {
        text.code_left = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        text.code = c & (0x3F >> text.code_left);
    }
}

// ---- Drawing ----

// The 256 colors: 16 of our own, 6 x 6 x 6 mixtures, and 24 kinds of gray
static unsigned int get_color(unsigned int n) {
    static const unsigned int first[16] = {
        0x000000, 0xCC3333, 0x33AA33, 0xBB8822, 0x4477DD, 0xAA55BB, 0x22AAAA, 0xCCCCCC,
        0x777777, 0xFF6666, 0x66DD66, 0xFFDD55, 0x77AAFF, 0xEE88FF, 0x66DDDD, 0xFFFFFF,
    };
    if (n < 16) return first[n];
    if (n >= 232) return ((n - 232) * 10 + 8) * 0x010101;
    unsigned int red = (n - 16) / 36, green = (n - 16) / 6 % 6, blue = (n - 16) % 6;
    return (red ? red * 40 + 55 : 0) << 16 | (green ? green * 40 + 55 : 0) << 8 |
           (blue ? blue * 40 + 55 : 0);
}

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

static void draw_cell(int row, int column, unsigned int cell) {
    const unsigned char *shape = font[(cell & 0xFF) - FONT_FIRST];
    unsigned int fg = to_screen_color(get_color(cell >> 8 & 0xFF));
    unsigned int bg = to_screen_color(get_color(cell >> 16 & 0xFF));
    for (int y = 0; y < FONT_HEIGHT; y++) {
        unsigned int *pixel = pixel_row(row * FONT_HEIGHT + y) + column * FONT_WIDTH;
        unsigned char lines = (cell & UNDERLINE) && y == FONT_HEIGHT - 2 ? 0xFF : shape[y];
        for (int x = 0; x < FONT_WIDTH; x++)
            pixel[x] = lines & (0x80 >> x) ? fg : bg;
    }
}

// Draw the cells that have changed
static void draw_text(int all) {
    // What the screen should look like, and what it does look like
    static unsigned int wanted[MAX_ROWS][MAX_COLUMNS] __attribute__((aligned(8)));
    static unsigned int drawn[MAX_ROWS][MAX_COLUMNS];

    // Copy it first, so that printing only has to wait for that and not for the drawing
    uart_lock();
    for (int row = 0; row < text.all_rows; row++) {
        const unsigned long *from = (const unsigned long *)text_row(row);
        unsigned long *to = (unsigned long *)wanted[row];
        for (unsigned int i = 0; i < sizeof(wanted[0]) / sizeof(*to); i++)
            to[i] = from[i];
    }
    int column = text.column < text.columns ? text.column : text.columns - 1;
    unsigned int *cursor = &wanted[text.row][column];
    int hidden = text.cursor_hidden;
    uart_unlock();
    if (!hidden) *cursor = CELL(*cursor & 0xFF, *cursor >> 16 & 0xFF, *cursor >> 8 & 0xFF);

    if (all)        // Also what is not in any cell
        for (unsigned int y = 0; y < screen.height; y++)
            for (unsigned int x = 0; x < screen.width; x++)
                pixel_row(y)[x] = 0;

    for (int row = 0; row < text.all_rows; row++)
        for (int i = 0; i < text.all_columns; i++)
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
    info->columns = text.all_columns;
    info->rows = text.all_rows;
    return 0;
}

int screen_set_text_size(unsigned long rows, unsigned long columns) {
    if (!screen.pixels) return ERR_SCREEN;
    if (rows > 1000 || columns > 1000 || !rows != !columns) return ERR_ARGUMENT;
    task_t *task = get_current_task();
    if (task->text_rows == rows && task->text_columns == columns) return 0;
    task->text_rows = rows;
    task->text_columns = columns;
    uart_lock();
    if (text.page == &text.pages[1]) {
        enter_second_page();
        changes++;
    }
    uart_unlock();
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
    text.all_columns = limit(width / FONT_WIDTH, 1, MAX_COLUMNS);
    text.all_rows = limit(height / FONT_HEIGHT, 1, MAX_ROWS);
    normal_colors();
    for (int page = 1; page >= 0; page--) {
        use_page(page, text.all_rows, text.all_columns);
        for (int row = 0; row < text.rows; row++) {
            text.page->order[row] = row;
            clear_cells(row, 0, text.columns);
        }
        save_cursor();
    }
    screen.pixels = (unsigned char *)(unsigned long)memory;
}
