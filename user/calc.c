// calc.c - A calculator

#include "user.h"

#define MAX_DEPTH 50            // Brackets in brackets, or the stack would get too big

static const char *next;        // What is left to read
static int depth;

static void __attribute__((noreturn)) fail(const char *why) {
    if (*next) print_error("calc: %s at: %s\n", why, next);
    else       print_error("calc: %s at the end\n", why);
    exit(1);
}

static void skip_spaces(void) {
    while (*next == ' ') next++;
}

// If this comes next, read it
static int accept(const char *text) {
    skip_spaces();
    int n = 0;
    for (; text[n]; n++)
        if (next[n] != text[n]) return 0;
    next += n;
    return 1;
}

static double sum(void);

static double brackets(void) {
    if (!accept("(")) fail("I expected a (");
    double x = sum();
    if (!accept(")")) fail("I expected a )");
    return x;
}

// A number, a function, or something in brackets
static double value(void) {
    if (++depth > MAX_DEPTH) fail("too many brackets or minus signs");
    double x;
    const char *end;
    skip_spaces();
    if (accept("-"))         x = -value();
    else if (accept("sqrt")) x = sqrt(brackets());
    else if (accept("sin"))  x = sin(brackets());
    else if (accept("cos"))  x = cos(brackets());
    else if (accept("exp"))  x = exp(brackets());
    else if (accept("log"))  x = log(brackets());
    else if (accept("pi"))   x = PI;
    else if (*next == '(')   x = brackets();
    else if ((end = read_double(next, &x))) next = end;
    else fail("I expected a number");
    depth--;
    return x;
}

static double product(void) {
    double x = value();
    while (1) {
        if (accept("*"))      x *= value();
        else if (accept("/")) x /= value();
        else return x;
    }
}

static double sum(void) {
    double x = product();
    while (1) {
        if (accept("+"))      x += product();
        else if (accept("-")) x -= product();
        else return x;
    }
}

int main(int argc, char *argv[]) {
    if (argc != 2) {
        print_error("Usage: calc 'SUM', such as calc '2 * (sin(0.5) + 1.25)'\n"
                    "It knows + - * / ( ) pi sqrt sin cos exp log\n");
        return 1;
    }
    next = argv[1];
    double x = sum();
    skip_spaces();
    if (*next) fail("I don't understand this");
    printf("%.10f\n", x);
    return 0;
}
