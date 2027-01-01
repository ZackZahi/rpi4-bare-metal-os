// console.c - Line input for programs (see console.h)

#include "console.h"
#include "uart.h"
#include "vm.h"
#include "task.h"
#include "smp.h"

#define LINE_SIZE 256

// The rest of a line, if the process didn't take all of it. Two processes that share
// the keyboard can both be in here, so what the user is typing is on the stack of
// whoever reads it, and only this is shared.
static struct {
    char text[LINE_SIZE];
    unsigned int used;      // Bytes in text
    unsigned int reader;    // Task ID of that process
} rest;
static spinlock_t rest_lock = SPINLOCK_INIT;

static void copy_bytes(char *dst, const char *src, unsigned long size) {
    while (size--) *dst++ = *src++;
}

// Let the user type and edit one line. Returns its length.
static unsigned int read_line(char *text) {
    unsigned int used = 0;
    while (1) {
        unsigned char c = uart_getc();
        if (c == '\r' || c == '\n') {
            text[used++] = '\n';
            uart_puts("\n");
            return used;
        }
        if (c == KEY_CTRL_C) {                  // Only if the process catches it
            text[0] = '\n';
            uart_puts("^C\n");
            return 1;
        }
        if (c == 0x04)                          // Ctrl+D: that's all
            return used;
        if ((c == 0x7F || c == 0x08) && used > 0) {
            used--;
            uart_puts("\b \b");
        }
        if (c == 0x15)                          // Ctrl+U: start again
            for (; used > 0; used--) uart_puts("\b \b");
        if (c >= 32 && c < 127 && used < LINE_SIZE - 1) {
            text[used++] = c;
            uart_putc(c);
        }
    }
}

int console_ready(void) {
    return uart_input_waiting() || (rest.reader == get_current_task()->id && rest.used > 0);
}

long console_read(unsigned long user_buf, unsigned long size) {
    if (size == 0) return 0;
    char text[LINE_SIZE];
    unsigned int used = 0;

    // What another process left isn't for us
    unsigned int self = get_current_task()->id;
    unsigned long flags = spin_lock_irqsave(&rest_lock);
    if (rest.reader == self) {
        used = rest.used;
        copy_bytes(text, rest.text, used);
        rest.used = 0;
    }
    spin_unlock_irqrestore(&rest_lock, flags);
    if (used == 0) used = read_line(text);

    unsigned long n = used < size ? used : size;
    if (vm_copy_to_user(user_buf, text, n) != 0) return ERR_ADDRESS;
    if (n < used) {
        flags = spin_lock_irqsave(&rest_lock);
        rest.reader = self;
        rest.used = used - n;
        copy_bytes(rest.text, text + n, rest.used);
        spin_unlock_irqrestore(&rest_lock, flags);
    }
    return n;
}
