// screen.h - The screen on the HDMI port
//
// It shows what goes to the serial port (uart.c gives us every character), or what a
// program draws. If the firmware gives us no screen, all of this does nothing.

#ifndef SCREEN_H
#define SCREEN_H

#include "syscall.h"

// Ask the firmware for a screen. Before mmu_init(), which needs to know where it is.
void screen_init(void);

// The screen's memory, in the graphics processor's part of the RAM. Returns its size in
// bytes, or 0 if there is no screen.
unsigned long screen_memory(unsigned long *start);

// Add a character to the text, or a piece of an escape sequence. Only for uart_putc(),
// which holds the output lock.
void screen_putc(unsigned char c);

// From now on, a kernel task draws the text. Before, each new line is drawn right away.
// Call once the scheduler is running.
void screen_start_task(void);

// For a core that is about to halt: show the text now
void screen_show_fatal(void);

// For the system calls. screen_draw() only takes the screen of the current process.
int screen_get_info(screen_info_t *info);
int screen_draw(const screen_area_t *area);
int screen_set_text_size(unsigned long rows, unsigned long columns);

// A process has ended, or doesn't want to draw any more: if the screen is showing what it
// drew, show the text again. Can be called with scheduler_lock held.
void screen_release(unsigned int task_id);

#endif // SCREEN_H
