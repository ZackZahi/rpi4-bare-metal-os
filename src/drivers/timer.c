// timer.c - ARM Generic Timer driver for Raspberry Pi 4
//
// SMP-safe: timer_freq is read from the hardware register directly
// rather than relying on a static variable that only core 0 sets.
// Each core has its own physical timer (cntp_cval_el0, cntp_ctl_el0).

#include "timer.h"
#include "smp.h"

// Global tick counter (incremented by core 0 only for system uptime)
static volatile unsigned long tick_count = 0;

// Timer interval in ticks (set once by core 0, read by all)
static volatile unsigned long timer_interval = 0;

// When each core's next tick is due
static unsigned long next_tick[NUM_CORES];

unsigned long timer_get_frequency(void) {
    unsigned long freq;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    return freq;
}

unsigned long timer_get_ticks(void) {
    unsigned long ticks;
    asm volatile("mrs %0, cntpct_el0" : "=r"(ticks));
    return ticks;
}

void timer_init(unsigned int interval_ms) {
    unsigned long freq = timer_get_frequency();

    // Calculate and store interval (all cores use the same value)
    unsigned long interval = (freq / 1000) * interval_ms;
    timer_interval = interval;

    // First tick is one interval from now
    next_tick[smp_core_id()] = timer_get_ticks() + interval;
    timer_arm(0);

    // Enable timer, unmask interrupt
    unsigned long ctrl = 1;
    asm volatile("msr cntp_ctl_el0, %0" :: "r"(ctrl));
}

int timer_handle_irq(void) {
    unsigned int core = smp_core_id();
    int ticked = 0;

    // A loop, so that ticks missed while IRQs were off still count
    while (timer_get_ticks() >= next_tick[core]) {
        next_tick[core] += timer_interval;
        ticked = 1;
        // Every core gets this interrupt, but only core 0 keeps system time
        if (core == 0)
            tick_count++;
    }

    timer_arm(0);
    return ticked;
}

void timer_arm(unsigned long deadline) {
    unsigned long when = next_tick[smp_core_id()];
    if (deadline && deadline < when)
        when = deadline;
    // A time that has already passed fires straight away
    asm volatile("msr cntp_cval_el0, %0" :: "r"(when));
    asm volatile("isb");
}

unsigned long timer_ms_to_ticks(unsigned int ms) {
    return (timer_get_frequency() / 1000) * ms;
}

unsigned long timer_get_tick_count(void) {
    return tick_count;
}

unsigned long timer_ticks_to_us(unsigned long ticks) {
    // In two parts, because ticks * 1000000 would be too big after a few days
    unsigned long freq = timer_get_frequency();
    return ticks / freq * 1000000 + ticks % freq * 1000000 / freq;
}

unsigned long timer_get_us(void) {
    return timer_ticks_to_us(timer_get_ticks());
}

static volatile unsigned long date_at_power_on;     // In microseconds since 1970

unsigned long clock_get(void) {
    return date_at_power_on + timer_get_us();
}

void clock_set(unsigned long us) {
    date_at_power_on = us - timer_get_us();
}

void timer_delay_ms(unsigned int ms) {
    unsigned long freq = timer_get_frequency();
    unsigned long start = timer_get_ticks();
    unsigned long ticks_to_wait = (freq / 1000) * ms;

    while ((timer_get_ticks() - start) < ticks_to_wait) {
        asm volatile("nop");
    }
}
