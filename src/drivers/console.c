// console.c - Line input for programs (see console.h)

#include "console.h"
#include "uart.h"
#include "vm.h"

#define LINE_SIZE 256

static struct {
    char text[LINE_SIZE];
    unsigned int used;      // Bytes in text
    unsigned int read;      // How many of those the process already has
} line;

void console_reset(void) {
    line.used = 0;
    line.read = 0;
}

static void erase_last(void) {
    line.used--;
    uart_puts("\b \b");
}

// Let the user type and edit one line
static void read_line(void) {
    console_reset();
    while (1) {
        unsigned char c = uart_getc();
        if (c == '\r' || c == '\n') {
            line.text[line.used++] = '\n';
            uart_puts("\n");
            return;
        }
        if (c == 0x04)                          // Ctrl+D: that's all
            return;
        if ((c == 0x7F || c == 0x08) && line.used > 0)
            erase_last();
        if (c == 0x15)                          // Ctrl+U: start again
            while (line.used > 0) erase_last();
        if (c >= 32 && c < 127 && line.used < LINE_SIZE - 1) {
            line.text[line.used++] = c;
            uart_putc(c);
        }
    }
}

long console_read(unsigned long user_buf, unsigned long size) {
    if (size == 0) return 0;
    if (line.read == line.used) read_line();

    unsigned long n = line.used - line.read;
    if (n > size) n = size;
    if (vm_copy_to_user(user_buf, line.text + line.read, n) != 0) return -1;
    line.read += n;
    return n;
}
