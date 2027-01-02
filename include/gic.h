// gic.h - GIC-400 + ARM Local Peripherals interrupt controller

#ifndef GIC_H
#define GIC_H

// Initialize the GIC-400 distributor + CPU interface (call once from core 0)
void gic_init(void);

// Initialize GIC CPU interface for a secondary core
void gic_init_core(void);

// Enable a specific interrupt in the GIC
void gic_enable_interrupt(unsigned int int_id);

// Let any core take a shared interrupt (number 32 and up), not just core 0.
// Several cores may then run its handler at once, so the handler needs a lock.
void gic_target_all_cores(unsigned int int_id);

// Enable the physical timer IRQ via ARM Local Peripherals
void gic_enable_timer_irq(void);              // Core 0 (backward compat)
void gic_enable_timer_irq_core(unsigned int core_id);  // Any core

// Check if timer IRQ is pending
int gic_timer_irq_pending(void);
int gic_timer_irq_pending_core(unsigned int core_id);

// Acknowledge the next pending interrupt. The low 10 bits are its number
// (GIC_SPURIOUS or above: none). Pass the whole value to gic_end_interrupt().
unsigned int gic_get_interrupt(void);
#define GIC_INT_ID(ack)     ((ack) & 0x3FF)
#define GIC_SPURIOUS        1020
#define GIC_TIMER           30      // Each core's own timer
#define GIC_UART            153     // Serial port (shared interrupt 121 + 32)
#define GIC_USB             105     // USB controller (73 + 32)

// Signal end of interrupt
void gic_end_interrupt(unsigned int ack);

// Interrupt one core sends another to make it run the scheduler now
#define GIC_SGI_RESCHEDULE  0
void gic_send_sgi(unsigned int core_id, unsigned int int_id);

#endif // GIC_H
