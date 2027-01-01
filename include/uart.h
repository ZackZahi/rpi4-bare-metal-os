// uart.h - UART driver header

#ifndef UART_H
#define UART_H

// Initialize UART
void uart_init(void);

// Output functions. All of it also appears on the screen, if there is one (screen.h).
void uart_putc(unsigned char c);
void uart_puts(const char* str);
void uart_put_hex(unsigned long value);
void uart_put_dec(unsigned long value);

// Hold the output so other cores can't print in the middle of a line.
// IRQs are off until uart_unlock(), so don't sleep in between.
void uart_lock(void);
void uart_unlock(void);
void uart_lock_abandon(void);       // For a core that is about to halt

// Input: an interrupt stores each key in a buffer until a task reads it
void uart_rx_init(void);            // Call once the scheduler is running
void uart_handle_irq(void);         // Called from irq_handler_c

// These can only be used by tasks, after uart_rx_init(), and never between
// uart_lock() and uart_unlock()
unsigned char uart_getc(void);      // Sleeps until a key arrives
int uart_getc_nonblock(void);       // Non-blocking read (-1 if no data)

// For other keyboards: as if these characters had arrived at the serial port, all of them or,
// if there is no room, none. Only for a kernel task, and not while holding a spinlock.
void uart_type(const char *keys, int count);
int uart_input_waiting(void);       // Are there keys that nobody has read yet?

// For the scheduler and read_key(): is there a Ctrl+C that nobody has read yet? Then throw it away, with
// everything typed before it, and return 1. The caller holds scheduler_lock.
int uart_take_ctrl_c(void);

// Is there a Ctrl+C in the queue? The caller holds scheduler_lock.
int uart_ctrl_c_waiting(void);

// Task 0 calls this twice a second while the shell or a program runs. If the buffer is full
// and nobody has read a key since the last call, throw its content away.
// Otherwise a Ctrl+C typed after all that would never be seen.
void uart_drop_stuck_input(void);

// Line input with echo
void uart_gets(char* buffer, int max_len);

#endif // UART_H
