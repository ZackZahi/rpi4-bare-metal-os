// mailbox.h - Questions to the Pi's firmware

#ifndef MAILBOX_H
#define MAILBOX_H

#define MAILBOX_BOARD_REVISION  0x00010002  // 1 number: the model, and how much RAM
#define MAILBOX_ARM_MEMORY      0x00010005  // 2 numbers: start and size
#define MAILBOX_CLOCK_RATE      0x00030002  // 2 numbers: clock (you fill it in) and rate

// Ask one question. `values` has `count` numbers (at most 8): what the question needs,
// and then the answer. Returns 0, or -1 if there was no answer.
// Only for task 0 while the system starts: two questions can't be asked at once.
int mailbox_ask(unsigned int question, unsigned int *values, int count);

#endif // MAILBOX_H
