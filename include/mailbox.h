// mailbox.h - Questions to the Pi's firmware

#ifndef MAILBOX_H
#define MAILBOX_H

#define MAILBOX_BOARD_REVISION  0x00010002  // 1 number: the model, and how much RAM
#define MAILBOX_ARM_MEMORY      0x00010005  // 2 numbers: start and size
#define MAILBOX_SET_POWER       0x00028001  // 2 numbers: device, and bits: 0 = on, 1 = wait for it
#define MAILBOX_CLOCK_RATE      0x00030002  // 2 numbers: clock (you fill it in) and rate

// For the screen (screen.c). You fill in what you want, and the answer is what you got.
#define MAILBOX_SCREEN_MEMORY       0x00040001  // 2 numbers: alignment in, address and size out
#define MAILBOX_SCREEN_PITCH        0x00040008  // 1 number: bytes per line (only an answer)
#define MAILBOX_SCREEN_SIZE         0x00048003  // 2 numbers: width and height
#define MAILBOX_SCREEN_VIRTUAL_SIZE 0x00048004  // The same for the memory, which can be bigger
#define MAILBOX_SCREEN_DEPTH        0x00048005  // 1 number: bits per pixel
#define MAILBOX_SCREEN_COLOR_ORDER  0x00048006  // 1 number: 0 = blue is the lowest byte, 1 = red is
#define MAILBOX_SCREEN_OFFSET       0x00048009  // 2 numbers: which part of the memory to show

// Ask one question. `values` has `count` numbers (at most 8): what the question needs,
// and then the answer. Returns 0, or -1 if there was no answer.
// Only for task 0 while the system starts: two questions can't be asked at once.
int mailbox_ask(unsigned int question, unsigned int *values, int count);

// Ask several questions in one message. `tags` has `count` numbers (at most 45), and the
// answers replace them. Each question is: its number, the size of its values in bytes, 0,
// and the values. Returns 0, or -1 if there was no answer. Same rule as above.
int mailbox_send(unsigned int *tags, int count);

#endif // MAILBOX_H
