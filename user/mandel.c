// mandel.c - Draws the Mandelbrot set, and lets you travel through it

#include "user.h"

// Programs can't use floating point, so a number x is stored as x * ONE
#define SHIFT   28
#define ONE     (1L << SHIFT)
#define ROUNDS  200

#define LINES   4               // Drawn at once

// How many rounds until the point c = a + bi gets away from 0, if z = z * z + c?
static int count_rounds(long a, long b) {
    long x = 0, y = 0;
    for (int n = 0; n < ROUNDS; n++) {
        long xx = (x * x) >> SHIFT, yy = (y * y) >> SHIFT;
        if (xx + yy > 4 * ONE) return n;
        y = ((x * y) >> (SHIFT - 1)) + b;
        x = xx - yy + a;
    }
    return ROUNDS;
}

static unsigned int color(int n) {
    if (n == ROUNDS) return 0;
    // Each color goes up and down again, at its own speed
    int red = n * 9 % 512, green = n * 5 % 512, blue = (n * 13 + 80) % 512;
    if (red > 255) red = 511 - red;
    if (green > 255) green = 511 - green;
    if (blue > 255) blue = 511 - blue;
    return red << 16 | green << 8 | blue;
}

int main(void) {
    screen_info_t screen;
    int error = screen_info(&screen);
    unsigned int *pixels = error ? 0 : malloc(screen.width * LINES * sizeof(*pixels));
    if (!pixels) {
        print_error("mandel: %s\n", error_text(error ? error : ERR_NO_MEMORY));
        return 1;
    }
    printf("Look at the screen, but type here. Arrows: move, + and -: zoom, q: stop.\n");

    long first_step = 3 * ONE / screen.height;      // From one pixel to the next
    long step = first_step, center_x = -ONE / 2, center_y = 0;
    unsigned int y = 0;
    while (1) {
        // Go on drawing until there is a key. When the picture is complete, wait for one.
        int key = y < screen.height ? try_key() : read_key();
        if (key == 27) {                            // An arrow is 3 keys: 27, '[' and a letter
            key = read_key();
            if (key == '[') key = read_key();
            long distance = step * (screen.height / 4);
            if (key == 'A') center_y -= distance;
            if (key == 'B') center_y += distance;
            if (key == 'C') center_x += distance;
            if (key == 'D') center_x -= distance;
            if (center_x > 2 * ONE || center_x < -2 * ONE) center_x = center_x > 0 ? 2 * ONE : -2 * ONE;
            if (center_y > 2 * ONE || center_y < -2 * ONE) center_y = center_y > 0 ? 2 * ONE : -2 * ONE;
            y = 0;
        } else if (key == '+' || key == '=') {
            if (step > 1) step /= 2;
            y = 0;
        } else if (key == '-') {
            if (step < first_step) step *= 2;
            y = 0;
        } else if (key == 'q') {
            return 0;
        } else if (key < 0) {
            print_error("mandel: %s\n", error_text(key));
            return 1;
        }
        if (y >= screen.height) continue;

        unsigned int lines = screen.height - y < LINES ? screen.height - y : LINES;
        for (unsigned int i = 0; i < lines * screen.width; i++) {
            long dx = (long)(i % screen.width) - screen.width / 2;
            long dy = (long)(y + i / screen.width) - screen.height / 2;
            pixels[i] = color(count_rounds(center_x + dx * step, center_y + dy * step));
        }
        screen_area_t area = { 0, y, screen.width, lines, pixels, screen.width };
        error = draw(&area);
        if (error) {
            print_error("mandel: %s\n", error_text(error));
            return 1;
        }
        y += lines;
    }
}
