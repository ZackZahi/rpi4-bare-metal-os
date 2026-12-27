// uart.h - UART driver header

#ifndef UART_H
#define UART_H

// Initialize UART
void uart_init(void);

// Output functions
void uart_putc(unsigned char c);
void uart_puts(const char* str);
void uart_put_hex(unsigned long value);
void uart_put_dec(unsigned long value);

// Hold the output so other cores can't print in the middle of a line.
// IRQs are off until uart_unlock(), so don't sleep in between.
void uart_lock(void);
void uart_unlock(void);
void uart_lock_abandon(void);       // For a core that is about to halt

// Input functions
unsigned char uart_getc(void);      // Blocking read
int uart_getc_nonblock(void);       // Non-blocking read (-1 if no data)
int uart_has_data(void);            // Check if data available

// Line input with echo
void uart_gets(char* buffer, int max_len);

#endif // UART_H
