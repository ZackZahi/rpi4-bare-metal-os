// keyboard.c - Turns the reports of USB keyboards into characters (see keyboard.h)
//
// A keyboard doesn't say which character was typed, only which keys are down. The code of a
// key stands for its place, so what it means depends on the layout. This is the US one. For
// another, change the two tables.

#include "keyboard.h"
#include "timer.h"
#include "uart.h"

// Modifiers
#define CTRL        0x11        // Left or right
#define SHIFT       0x22
#define COMMAND     0x88        // The Windows key, or Cmd

// Codes of keys
#define KEY_ERROR       1       // In every place: too many keys are down
#define KEY_A           0x04
#define KEY_Z           0x1D
#define KEY_CAPS_LOCK   0x39
#define KEY_INSERT      0x49
#define KEY_NUM_LOCK    0x53
#define KEYPAD_FIRST    0x54
#define KEYPAD_1        0x59
#define KEYPAD_LAST     0x63
#define KEY_EXTRA       0x64    // Next to the left Shift on many European keyboards

#define LIGHT_NUM_LOCK  1
#define LIGHT_CAPS_LOCK 2

#define REPEAT_DELAY_MS 500
#define REPEAT_MS       33

// From KEY_A on, without and with Shift
static const char plain[] =
    "abcdefghijklmnopqrstuvwxyz1234567890\r\x1B\x7F\t -=[]\\\\;'`,./";
static const char shifted[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\r\x1B\x7F\t _+{}||:\"~<>?";

_Static_assert(sizeof(plain) == sizeof(shifted) && KEY_A + sizeof(plain) - 2 == 0x38,
               "the last one is the key with the slash");

// From KEY_INSERT on: what comes after Escape and '['
static const char *const special[] = {
    "2~", "H", "5~", "3~", "F", "6~",       // Insert, Home, Page Up, Delete, End, Page Down
    "C", "D", "B", "A",                     // Right, Left, Down, Up
};

static const char keypad[] = "/*-+\r1234567890.";

// From KEYPAD_1 on, if Num Lock is off. The same as in special[].
static const char *const keypad_special[] = {
    "F", "B", "6~", "D", 0, "C", "H", "A", "5~", "2~", "3~",
};

static unsigned char lights = LIGHT_NUM_LOCK;

// The key that is held down
static struct {
    keyboard_t *keyboard;       // 0 if there is none
    unsigned char key;
    unsigned long when;         // Time of the next repeat
} repeat;

static void type_special(const char *code) {
    char keys[4] = { '\x1B', '[' };
    int length = 2;
    while (*code) keys[length++] = *code++;
    uart_type(keys, length);
}

static void type_key(unsigned char key, unsigned char modifiers) {
    if (modifiers & COMMAND) return;    // A shortcut, but not one of ours

    if (key >= KEY_INSERT && key < KEY_INSERT + sizeof(special) / sizeof(special[0])) {
        type_special(special[key - KEY_INSERT]);
        return;
    }

    char c;
    if (key >= KEYPAD_FIRST && key <= KEYPAD_LAST) {
        if (key >= KEYPAD_1 && !(lights & LIGHT_NUM_LOCK)) {
            if (keypad_special[key - KEYPAD_1]) type_special(keypad_special[key - KEYPAD_1]);
            return;
        }
        c = keypad[key - KEYPAD_FIRST];
    } else if (key >= KEY_A && key < KEY_A + sizeof(plain) - 1) {
        int shift = (modifiers & SHIFT) != 0;
        if (key <= KEY_Z && (lights & LIGHT_CAPS_LOCK)) shift = !shift;
        c = (shift ? shifted : plain)[key - KEY_A];
    } else if (key == KEY_EXTRA) {
        c = (modifiers & SHIFT) ? '|' : '\\';
    } else {
        return;
    }

    // Ctrl with a letter, or with one of [ \ ] ^ _, is a character of its own
    if ((modifiers & CTRL) && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= '_')))
        c &= 0x1F;
    uart_type(&c, 1);
}

static int is_down(const keyboard_t *keyboard, unsigned char key) {
    for (int i = 0; i < KEYBOARD_KEYS; i++)
        if (keyboard->keys[i] == key) return 1;
    return 0;
}

void keyboard_reset(keyboard_t *keyboard) {
    keyboard->modifiers = 0;
    for (int i = 0; i < KEYBOARD_KEYS; i++)
        keyboard->keys[i] = 0;
}

void keyboard_report(keyboard_t *keyboard, const unsigned char *report, int size) {
    if (size < 2 + KEYBOARD_KEYS) return;
    const unsigned char *keys = report + 2;
    if (keys[0] == KEY_ERROR) return;       // It can't tell which keys are down

    keyboard->modifiers = report[0];
    for (int i = 0; i < KEYBOARD_KEYS; i++) {
        unsigned char key = keys[i];
        if (key == 0 || is_down(keyboard, key)) continue;   // It was down before
        if (key == KEY_CAPS_LOCK) {
            lights ^= LIGHT_CAPS_LOCK;
        } else if (key == KEY_NUM_LOCK) {
            lights ^= LIGHT_NUM_LOCK;
        } else {
            type_key(key, report[0]);
            repeat.keyboard = keyboard;
            repeat.key = key;
            repeat.when = timer_get_ticks() + timer_ms_to_ticks(REPEAT_DELAY_MS);
        }
    }
    for (int i = 0; i < KEYBOARD_KEYS; i++)
        keyboard->keys[i] = keys[i];

    if (repeat.keyboard == keyboard && !is_down(keyboard, repeat.key))
        repeat.keyboard = 0;
}

void keyboard_gone(keyboard_t *keyboard) {
    if (repeat.keyboard == keyboard) repeat.keyboard = 0;
    keyboard_reset(keyboard);
}

void keyboard_tick(void) {
    if (!repeat.keyboard || timer_get_ticks() < repeat.when) return;
    repeat.when = timer_get_ticks() + timer_ms_to_ticks(REPEAT_MS);
    // Ctrl+C held a bit too long must not stop the next program as well. And if the program
    // is slower than the repeat, it shouldn't go on long after the key is up.
    if ((repeat.keyboard->modifiers & CTRL) || uart_input_waiting()) return;
    type_key(repeat.key, repeat.keyboard->modifiers);
}

unsigned char keyboard_lights(void) {
    return lights;
}
