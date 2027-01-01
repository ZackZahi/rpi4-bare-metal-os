// mandel.c - Draws the Mandelbrot set, and lets you travel through it

#include "user.h"

#define ROUNDS      200
#define MORE_ROUNDS 40          // For each time you zoom in: the edge gets harder to see
#define MAX_ZOOM    40          // After that, a double can't tell two pixels apart

#define LINES   4               // Drawn at once

// How many rounds until the point c = a + bi gets away from 0, if z = z * z + c?
static int count_rounds(double a, double b, int max) {
    double x = 0, y = 0;
    for (int n = 0; n < max; n++) {
        double xx = x * x, yy = y * y;
        if (xx + yy > 4) return n;
        y = 2 * x * y + b;
        x = xx - yy + a;
    }
    return max;
}

static unsigned int color(int n, int max) {
    if (n == max) return 0;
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

    double step = 3.0 / screen.height;              // From one pixel to the next
    double center_x = -0.5, center_y = 0;
    int zoom = 0;
    unsigned int y = 0;
    while (1) {
        // Go on drawing until there is a key. When the picture is complete, wait for one.
        int key = y < screen.height ? try_key() : read_key();
        if (key == 27) {                            // An arrow is 3 keys: 27, '[' and a letter
            key = read_key();
            if (key == '[') key = read_key();
            double distance = step * (screen.height / 4);
            if (key == 'A') center_y -= distance;
            if (key == 'B') center_y += distance;
            if (key == 'C') center_x += distance;
            if (key == 'D') center_x -= distance;
            if (fabs(center_x) > 2) center_x = center_x > 0 ? 2 : -2;
            if (fabs(center_y) > 2) center_y = center_y > 0 ? 2 : -2;
            y = 0;
        } else if (key == '+' || key == '=') {
            if (zoom < MAX_ZOOM) { step /= 2; zoom++; }
            y = 0;
        } else if (key == '-') {
            if (zoom > 0) { step *= 2; zoom--; }
            y = 0;
        } else if (key == 'q') {
            return 0;
        } else if (key < 0) {
            print_error("mandel: %s\n", error_text(key));
            return 1;
        }
        if (y >= screen.height) continue;

        int rounds = ROUNDS + zoom * MORE_ROUNDS;
        unsigned int lines = screen.height - y < LINES ? screen.height - y : LINES;
        for (unsigned int i = 0; i < lines * screen.width; i++) {
            int dx = (int)(i % screen.width) - (int)screen.width / 2;
            int dy = (int)(y + i / screen.width) - (int)screen.height / 2;
            pixels[i] = color(count_rounds(center_x + dx * step, center_y + dy * step, rounds),
                              rounds);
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
