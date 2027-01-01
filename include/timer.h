// timer.h - ARM Generic Timer driver header

#ifndef TIMER_H
#define TIMER_H

// Initialize the timer with given interval in milliseconds
void timer_init(unsigned int interval_ms);

// Handle timer interrupt. Returns 1 if this core's 100ms tick is over, or 0
// if the timer went off early to wake a sleeping task.
int timer_handle_irq(void);

// Set this core's next interrupt: its next tick, or `deadline` if sooner.
// deadline is in timer_get_ticks() units, 0 for none.
void timer_arm(unsigned long deadline);

// Convert milliseconds to timer_get_ticks() units
unsigned long timer_ms_to_ticks(unsigned int ms);

// Get current tick count
unsigned long timer_get_tick_count(void);

// Get timer frequency
unsigned long timer_get_frequency(void);

// Get current timer ticks
unsigned long timer_get_ticks(void);

// Microseconds since the timer started, at power-on
unsigned long timer_get_us(void);

// Delay for specified milliseconds (polling-based)
void timer_delay_ms(unsigned int ms);

// ticks (of timer_get_ticks()) in microseconds
unsigned long timer_ticks_to_us(unsigned long ticks);

// The date and time, in microseconds since 1 January 1970 (UTC). The Pi has no clock for that,
// so until something sets it, this starts in 1970 at power-on.
unsigned long clock_get(void);
void clock_set(unsigned long us);

#endif // TIMER_H
