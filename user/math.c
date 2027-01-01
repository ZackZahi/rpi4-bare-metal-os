// math.c - Mathematical functions
//
// The CPU can add, multiply, divide and take square roots. The rest is done with
// series, sums such as x - x^3/3! + x^5/5! - ... These need few terms if x is small,
// so each function first turns its question into one about a small number.
//
// Typical errors are in the last digit or two of the 16 that a double has.

#include "user.h"

// Pi/2 and ln(2) have more digits than fit in a double. The next parts hold those.
#define HALF_PI         0x1.921fb54442d18p+0
#define HALF_PI_2       0x1.1a62633145c07p-54
#define HALF_PI_3       -0x1.f1976b7ed8fbcp-110
#define LN2             0x1.62e42fefa39efp-1
#define LN2_2           0x1.abc9e3b39803fp-56

typedef union {
    double value;
    unsigned long bits;         // 1 for the sign, 11 for the exponent, 52 for the digits
} double_bits_t;

// 2^n, for n from -1022 to 1023
static double power_of_2(int n) {
    double_bits_t d;
    d.bits = (unsigned long)(n + 1023) << 52;
    return d.value;
}

static long nearest(double x) {
    return (long)(x < 0 ? x - 0.5 : x + 0.5);
}

// x - n * part, without rounding in between
static double subtract(double x, double n, double part) {
    return __builtin_fma(-n, part, x);
}

// For x from -pi/4 to pi/4
static double small_sin(double x) {
    double z = x * x, sum = 0;
    for (int n = 16; n >= 2; n -= 2)
        sum = (1 - sum) * z / (n * (n + 1));
    return x - x * sum;
}

static double small_cos(double x) {
    double z = x * x, sum = 0;
    for (int n = 17; n >= 3; n -= 2)
        sum = (1 - sum) * z / (n * (n + 1));
    return 1 - (1 - sum) * z / 2;
}

// sin(x + quarters * pi/2)
static double sin_from(double x, int quarters) {
    if (!(fabs(x) <= 1e9)) return __builtin_nan("");
    double n = nearest(x / HALF_PI);
    x = subtract(subtract(subtract(x, n, HALF_PI), n, HALF_PI_2), n, HALF_PI_3);
    quarters += (long)n & 3;
    double result = quarters & 1 ? small_cos(x) : small_sin(x);
    return quarters & 2 ? -result : result;
}

double sin(double x) { return sin_from(x, 0); }
double cos(double x) { return sin_from(x, 1); }

double exp(double x) {
    if (x != x) return x;
    if (x > 710) return __builtin_inf();
    if (x < -746) return 0;

    // e^x = 2^n * e^rest
    int n = nearest(x / LN2);
    double rest = subtract(subtract(x, n, LN2), n, LN2_2), sum = 1;
    for (int i = 14; i >= 1; i--)
        sum = 1 + sum * rest / i;
    // In two steps, because 2^n itself can be too big or too small for a double
    return sum * power_of_2(n / 2) * power_of_2(n - n / 2);
}

double log(double x) {
    if (x != x || x == __builtin_inf()) return x;
    if (x < 0) return __builtin_nan("");
    if (x == 0) return -__builtin_inf();

    // x = 2^n * m, with m from about 0.7 to 1.4. So log(x) = n * log(2) + log(m).
    double_bits_t d = { x };
    int n = 0;
    if (d.bits >> 52 == 0) {    // Numbers this close to 0 are stored in another way
        d.value *= 0x1p54;
        n = -54;
    }
    n += (int)(d.bits >> 52) - 1023;
    d.bits = (d.bits & 0xFFFFFFFFFFFFFUL) | 1023UL << 52;
    if (d.value > 1.4142135623730951) {
        d.value /= 2;
        n++;
    }

    // log(m) = 2 * (s + s^3/3 + s^5/5 + ...)
    double f = d.value - 1, s = f / (2 + f), z = s * s, sum = 0;
    for (int i = 23; i >= 3; i -= 2)
        sum = (sum + 1.0 / i) * z;
    // 2 * s is f - s * f, and f has no rounding error
    return n * LN2 + (f - (s * (f - 2 * sum) - n * LN2_2));
}

// ---- Reading a number ----

static int is_digit(char c) {
    return c >= '0' && c <= '9';
}

const char *read_double(const char *s, double *value) {
    int negative = *s == '-', any = 0, after_point = 0;
    unsigned long digits = 0;
    int exponent = 0;           // The number is digits * 10^exponent
    if (negative) s++;

    for (; ; s++) {
        if (*s == '.' && !after_point) {
            after_point = 1;
        } else if (is_digit(*s)) {
            any = 1;
            if (digits < 1000000000000000000UL) {
                digits = digits * 10 + (*s - '0');
                exponent -= after_point;
            } else {
                exponent += !after_point;       // No room, and a double can't hold it
            }
        } else {
            break;
        }
    }
    if (!any) return 0;

    if (*s == 'e' || *s == 'E') {
        const char *p = s + 1;
        int minus = *p == '-', e = 0;
        if (*p == '-' || *p == '+') p++;
        if (is_digit(*p)) {
            for (; is_digit(*p); p++)
                if (e < 10000) e = e * 10 + (*p - '0');
            exponent += minus ? -e : e;
            s = p;
        }
    }

    // Powers of 10 up to 10^22 fit in a double exactly, so there is only one rounding
    // for most numbers that people type
    double result = digits;
    while (exponent != 0 && result != 0 && result != __builtin_inf()) {
        int step = exponent > 0 ? exponent : -exponent;
        if (step > 22) step = 22;
        double power = 1;
        for (int i = 0; i < step; i++) power *= 10;
        if (exponent > 0) { result *= power; exponent -= step; }
        else              { result /= power; exponent += step; }
    }
    *value = negative ? -result : result;
    return s;
}
