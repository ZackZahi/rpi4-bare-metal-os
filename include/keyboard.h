// keyboard.h - Turns the reports of USB keyboards into characters
//
// They go to the same place as those from the serial port (uart_type()), and look the same:
// an arrow is Escape, '[' and a letter. Only for the USB task.

#ifndef KEYBOARD_H
#define KEYBOARD_H

#define KEYBOARD_KEYS 6

typedef struct {
    unsigned char modifiers;            // Shift, Ctrl and so on that are down
    unsigned char keys[KEYBOARD_KEYS];  // Codes of other keys that are down, or 0
} keyboard_t;

void keyboard_reset(keyboard_t *keyboard);

// The keyboard says which keys are down now. report: in the format of the "boot protocol",
// which all keyboards know: modifiers, an unused byte, and 6 keys.
void keyboard_report(keyboard_t *keyboard, const unsigned char *report, int size);

// It was unplugged: let go of its keys
void keyboard_gone(keyboard_t *keyboard);

// Call often. Repeats a key that is held down.
void keyboard_tick(void);

// Which lights should be on, as the keyboard wants it: bit 0 is Num Lock, bit 1 Caps Lock
unsigned char keyboard_lights(void);

#endif // KEYBOARD_H
