// bounce.c - Balls that bounce around on the screen, until you press a key

#include "user.h"

#define BALLS 12

typedef struct {
    int x, y, size;             // Its square: top left corner and width
    int speed_x, speed_y;       // Pixels per picture
    unsigned int color;
} ball_t;

static screen_info_t screen;
static unsigned int *picture;   // The whole screen

static void paint(const ball_t *ball, unsigned int color) {
    int r = ball->size / 2;
    for (int y = 0; y < ball->size; y++)
        for (int x = 0; x < ball->size; x++)
            if ((x - r) * (x - r) + (y - r) * (y - r) < r * r)
                picture[(ball->y + y) * screen.width + ball->x + x] = color;
}

static void move(int *position, int *speed, int max) {
    *position += *speed;
    if (*position < 0 || *position > max) {
        *speed = -*speed;
        *position = *position < 0 ? 0 : max;
    }
}

int main(void) {
    static const unsigned int colors[] = { 0xFF5555, 0x55DD55, 0x5599FF, 0xFFCC33, 0xDD66FF, 0x44DDDD };
    int error = screen_info(&screen);
    if (!error) {
        picture = calloc(screen.width * screen.height, sizeof(*picture));
        if (!picture) error = ERR_NO_MEMORY;
    }
    screen_area_t all = { 0, 0, screen.width, screen.height, picture, screen.width };
    if (!error) error = draw(&all);
    if (error) {
        print_error("bounce: %s\n", error_text(error));
        return 1;
    }
    printf("Look at the screen. Press any key here to stop.\n");

    static ball_t balls[BALLS];
    for (int i = 0; i < BALLS; i++)
        balls[i] = (ball_t){ i * 90 + 10, i * 37 + 10, 40 + i * 5, 3 + i % 4, 2 + i % 5, colors[i % 6] };

    while (try_key() == KEY_NONE) {
        ball_t old[BALLS];
        for (int i = 0; i < BALLS; i++) {
            old[i] = balls[i];
            paint(&balls[i], 0);
        }
        for (int i = 0; i < BALLS; i++) {
            ball_t *ball = &balls[i];
            move(&ball->x, &ball->speed_x, screen.width - ball->size);
            move(&ball->y, &ball->speed_y, screen.height - ball->size);
            paint(ball, ball->color);
        }
        // Only the squares where a ball is or was, because the whole screen takes longer
        for (int i = 0; i < BALLS; i++) {
            int x = old[i].x < balls[i].x ? old[i].x : balls[i].x;
            int y = old[i].y < balls[i].y ? old[i].y : balls[i].y;
            int width = old[i].x + balls[i].x - 2 * x + balls[i].size;
            int height = old[i].y + balls[i].y - 2 * y + balls[i].size;
            screen_area_t area = { x, y, width, height, &picture[y * screen.width + x], screen.width };
            if ((error = draw(&area)) != 0) {
                print_error("bounce: %s\n", error_text(error));
                return 1;
            }
        }
        sleep_ms(16);
    }
    while (try_key() < KEY_NONE) { }    // An arrow is 3 keys. Don't leave the rest for the shell.
    return 0;
}
