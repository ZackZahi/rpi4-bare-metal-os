// uart.c - UART driver for Raspberry Pi 4

#include "uart.h"
#include "screen.h"
#include "smp.h"
#include "sync.h"

// UART0 memory-mapped registers for Raspberry Pi 4
#define MMIO_BASE       0xFE000000  // Pi 4 peripheral base

#define UART0_DR        ((volatile unsigned int*)(MMIO_BASE + 0x00201000))
#define UART0_FR        ((volatile unsigned int*)(MMIO_BASE + 0x00201018))
#define UART0_IBRD      ((volatile unsigned int*)(MMIO_BASE + 0x00201024))
#define UART0_FBRD      ((volatile unsigned int*)(MMIO_BASE + 0x00201028))
#define UART0_LCRH      ((volatile unsigned int*)(MMIO_BASE + 0x0020102C))
#define UART0_CR        ((volatile unsigned int*)(MMIO_BASE + 0x00201030))
#define UART0_IMSC      ((volatile unsigned int*)(MMIO_BASE + 0x00201038))
#define UART0_ICR       ((volatile unsigned int*)(MMIO_BASE + 0x00201044))

// GPIO registers
#define GPFSEL1         ((volatile unsigned int*)(MMIO_BASE + 0x00200004))
#define GPIO_PUP_PDN_CNTRL_REG0 ((volatile unsigned int*)(MMIO_BASE + 0x002000E4))

// UART Flag Register bits
#define UART_FR_RXFE    (1 << 4)    // Receive FIFO empty
#define UART_FR_TXFF    (1 << 5)    // Transmit FIFO full

// Receive interrupts: the FIFO is half full, or it has data and the line has
// gone quiet (so a single key press counts too)
#define UART_RX_INTS    ((1 << 4) | (1 << 6))

// Initialize UART
void uart_init(void) {
    // Disable UART0
    *UART0_CR = 0x00000000;
    
    // Setup GPIO pins 14 and 15 for UART
    unsigned int selector = *GPFSEL1;
    selector &= ~(7 << 12);  // Clear GPIO 14
    selector |= 4 << 12;      // Set to alt0
    selector &= ~(7 << 15);  // Clear GPIO 15
    selector |= 4 << 15;      // Set to alt0
    *GPFSEL1 = selector;
    
    // Pulls (Pi 4 has 2 bits per pin): none on TX, pull-up on RX so the
    // line idles high when nothing is plugged in
    unsigned int pulls = *GPIO_PUP_PDN_CNTRL_REG0;
    pulls &= ~((3u << 28) | (3u << 30));  // GPIO 14, 15: no pull
    pulls |= 1u << 30;                    // GPIO 15: pull-up
    *GPIO_PUP_PDN_CNTRL_REG0 = pulls;
    
    // Clear pending interrupts
    *UART0_ICR = 0x7FF;
    
    // Set baud rate to 115200
    // UART clock = 48MHz on Pi 4, divider = 48000000 / (16 * 115200) = 26.04
    *UART0_IBRD = 26;
    *UART0_FBRD = 3;
    
    // Enable FIFO, 8-bit data transmission
    *UART0_LCRH = (1 << 4) | (1 << 5) | (1 << 6);
    
    // Enable UART0, receive, and transmit
    *UART0_CR = (1 << 0) | (1 << 8) | (1 << 9);
}

// ---- Output lock ----
// Keeps output from different cores from mixing. The core that holds it can
// take it again, so a caller can lock a whole line and still use uart_puts().

static spinlock_t tx_lock = SPINLOCK_INIT;
static volatile int tx_owner = -1;      // Core holding tx_lock, or -1
static int tx_depth = 0;
static unsigned long tx_flags;

// Exclusive load/store isn't reliable on real hardware until the MMU is on.
// Only core 0 is running before that, so no lock is needed.
static int locks_usable(void) {
    unsigned long sctlr;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    return sctlr & 1;
}

void uart_lock(void) {
    if (!locks_usable()) return;
    unsigned long flags = irq_save();
    int core = smp_core_id();
    if (tx_owner != core) {
        spin_lock(&tx_lock);
        tx_owner = core;
        tx_flags = flags;
    }
    tx_depth++;
}

void uart_unlock(void) {
    if (!locks_usable()) return;
    if (--tx_depth > 0) return;
    unsigned long flags = tx_flags;
    tx_owner = -1;
    spin_unlock(&tx_lock);
    irq_restore(flags);
}

// For a core that is about to halt: let go of the lock however deep it is held
void uart_lock_abandon(void) {
    if (tx_owner != (int)smp_core_id()) return;
    tx_depth = 0;
    tx_owner = -1;
    spin_unlock(&tx_lock);
}

// Send a character via UART, and show it on the screen
void uart_putc(unsigned char c) {
    uart_lock();
    // Wait for UART to become ready to transmit
    while(*UART0_FR & UART_FR_TXFF) { }
    *UART0_DR = c;
    screen_putc(c);
    uart_unlock();
}

// Send a string via UART
void uart_puts(const char* str) {
    uart_lock();
    while(*str) {
        if(*str == '\n') {
            uart_putc('\r');  // Add carriage return for newlines
        }
        uart_putc(*str++);
    }
    uart_unlock();
}

// Print a number in hexadecimal
void uart_put_hex(unsigned long value) {
    const char hex_chars[] = "0123456789ABCDEF";
    uart_lock();
    uart_puts("0x");
    for(int i = 60; i >= 0; i -= 4) {
        uart_putc(hex_chars[(value >> i) & 0xF]);
    }
    uart_unlock();
}

// Print a number in decimal
void uart_put_dec(unsigned long value) {
    if(value == 0) {
        uart_putc('0');
        return;
    }
    
    char buffer[20];
    int i = 0;
    
    while(value > 0) {
        buffer[i++] = '0' + (value % 10);
        value /= 10;
    }
    
    uart_lock();
    while(i > 0) {
        uart_putc(buffer[--i]);
    }
    uart_unlock();
}

// ---- Input ----
// The interrupt handler moves bytes from the UART's small FIFO to rx_queue.
// A task that wants a key sleeps in msgq_receive() until there is one.
//
// If rx_queue fills up, the handler turns the interrupt off and leaves the
// rest in the FIFO. Reading a byte makes room, so that turns it on again.
//
// Ctrl+C doesn't go in the queue while a program has the keyboard. The
// handler kills the program itself, which also works if that never reads. Only a
// program that asked for it, like the shell, gets Ctrl+C as a key. Ctrl+\ kills
// that one too. If that shell starts a program before it has read the key, the
// Ctrl+C was meant for the program: see uart_take_ctrl_c().

#define RX_QUEUE_SIZE   256
#define CTRL_BACKSLASH  0x1C

static spinlock_t rx_lock = SPINLOCK_INIT;
static msgq_t rx_queue;
static unsigned char rx_buffer[RX_QUEUE_SIZE];
static volatile unsigned int rx_reads;      // Bytes that tasks have read

void uart_rx_init(void) {
    msgq_init(&rx_queue, rx_buffer, 1, RX_QUEUE_SIZE);

    // Collect anything typed during boot, then let interrupts do it
    unsigned long flags = irq_save();
    uart_handle_irq();
    irq_restore(flags);
    *UART0_IMSC = UART_RX_INTS;
}

// A key from the serial port or a USB keyboard. The caller holds rx_lock.
static void receive_key(unsigned char c) {
    if (c == KEY_CTRL_C || c == CTRL_BACKSLASH)
        foreground_ctrl_c(c, c == CTRL_BACKSLASH, &rx_queue);
    else
        msgq_send_from_irq(&rx_queue, &c);
    event_signal(&io_event);
}

// Emptying the FIFO is also what clears the interrupt. The lock is needed
// because several cores can get here for the same key, and two of them reading
// the FIFO at once would mix up the order.
void uart_handle_irq(void) {
    spin_lock(&rx_lock);
    while (!(*UART0_FR & UART_FR_RXFE)) {
        if (msgq_is_full(&rx_queue)) {
            *UART0_IMSC = 0;
            asm volatile("dsb sy" ::: "memory");
            // Check again: if a task emptied the queue just before we turned
            // the interrupt off, nobody would turn it back on
            if (msgq_is_full(&rx_queue)) break;
            *UART0_IMSC = UART_RX_INTS;
        }
        receive_key(*UART0_DR & 0xFF);
    }
    spin_unlock(&rx_lock);
}

void uart_type(const char *keys, int count) {
    unsigned long flags = spin_lock_irqsave(&rx_lock);
    // Ctrl+C must always get through. It empties the queue if it stops a program.
    int fits = rx_queue.count + count <= RX_QUEUE_SIZE;
    for (int i = 0; i < count; i++)
        if (fits || keys[i] == KEY_CTRL_C || keys[i] == CTRL_BACKSLASH)
            receive_key(keys[i]);
    spin_unlock_irqrestore(&rx_lock, flags);
}

int uart_input_waiting(void) {
    return *(volatile unsigned int *)&rx_queue.count != 0;
}

// Read a character, sleeping until there is one
unsigned char uart_getc(void) {
    unsigned char c;
    msgq_receive(&rx_queue, &c);
    rx_reads++;
    *UART0_IMSC = UART_RX_INTS;
    return c;
}

// Read a character (non-blocking)
// Returns -1 if no data available
int uart_getc_nonblock(void) {
    unsigned char c;
    if (!msgq_try_receive(&rx_queue, &c))
        return -1;
    rx_reads++;
    *UART0_IMSC = UART_RX_INTS;
    return c;
}

int uart_take_ctrl_c(void) {
    for (unsigned int n = rx_queue.count; n > 0; n--) {
        if (rx_buffer[(rx_queue.first + n - 1) % RX_QUEUE_SIZE] != KEY_CTRL_C) continue;
        rx_queue.first = (rx_queue.first + n) % RX_QUEUE_SIZE;
        rx_queue.count -= n;
        *UART0_IMSC = UART_RX_INTS;     // There is room now
        return 1;
    }
    return 0;
}

int uart_ctrl_c_waiting(void) {
    for (unsigned int n = 0; n < rx_queue.count; n++)
        if (rx_buffer[(rx_queue.first + n) % RX_QUEUE_SIZE] == KEY_CTRL_C) return 1;
    return 0;
}

void uart_drop_stuck_input(void) {
    static unsigned int last_reads;
    unsigned long flags = spin_lock_irqsave(&rx_lock);
    if (msgq_is_full(&rx_queue) && rx_reads == last_reads) {
        msgq_clear(&rx_queue);
        *UART0_IMSC = UART_RX_INTS;
    }
    last_reads = rx_reads;
    spin_unlock_irqrestore(&rx_lock, flags);
}

// Read a line of input with echo
// Supports backspace and basic line editing
void uart_gets(char* buffer, int max_len) {
    int pos = 0;
    
    while(1) {
        unsigned char c = uart_getc();
        
        // Handle Enter/Return
        if(c == '\r' || c == '\n') {
            buffer[pos] = '\0';
            uart_puts("\n");
            return;
        }
        
        // Handle Backspace (0x7F or 0x08)
        if(c == 0x7F || c == 0x08) {
            if(pos > 0) {
                pos--;
                uart_puts("\b \b");  // Erase character on screen
            }
            continue;
        }
        
        // Handle Ctrl+C
        if(c == 0x03) {
            uart_puts("^C\n");
            buffer[0] = '\0';
            return;
        }
        
        // Handle Ctrl+U (clear line)
        if(c == 0x15) {
            while(pos > 0) {
                uart_puts("\b \b");
                pos--;
            }
            continue;
        }
        
        // Handle printable characters
        if(c >= 32 && c < 127 && pos < max_len - 1) {
            buffer[pos++] = c;
            uart_putc(c);  // Echo character
        }
    }
}
