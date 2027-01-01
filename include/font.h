// font.h - The letters on the screen

#ifndef FONT_H
#define FONT_H

#define FONT_WIDTH  8
#define FONT_HEIGHT 16
#define FONT_FIRST  32      // The space. Up to 126, they have the same order as in ASCII.
#define FONT_COUNT  96
#define FONT_OTHER  127     // A box, for any character that we don't have

// One byte for each row of a character, from top to bottom. The highest bit is on the left.
extern const unsigned char font[FONT_COUNT][FONT_HEIGHT];

#endif // FONT_H
