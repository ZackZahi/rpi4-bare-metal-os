// date.c - Shows what day and time it is (in UTC), or sets that

#include "user.h"

static const char *const months[] = { "January", "February", "March", "April", "May", "June",
                                      "July", "August", "September", "October", "November",
                                      "December" };

static int days_in(int year, int month) {
    static const char days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return days[month - 1] + (month == 2 && leap);
}

static void show(void) {
    unsigned long seconds = get_clock(CLOCK_DATE) / 1000000;
    unsigned int days = seconds / 86400;
    int year = 1970, month = 1;
    unsigned int n;
    for (; days >= (n = 337 + days_in(year, 2)); year++) days -= n;
    for (; days >= (n = days_in(year, month)); month++) days -= n;
    unsigned int minute = seconds / 60 % 60, second = seconds % 60;
    printf("%u %s %d, %u:%u%u:%u%u UTC\n", days + 1, months[month - 1], year,
           (unsigned int)(seconds / 3600 % 24), minute / 10, minute % 10, second / 10, second % 10);
}

// Read numbers with this character between them. Returns how many, or 0 if something else
// is in the text.
static int read_numbers(const char *s, char between, int *numbers, int max) {
    for (int count = 0; count < max; s++) {
        int n = 0, digits = 0;
        for (; *s >= '0' && *s <= '9' && digits < 4; s++, digits++) n = n * 10 + (*s - '0');
        if (digits == 0) return 0;
        numbers[count++] = n;
        if (*s == '\0') return count;
        if (*s != between) return 0;
    }
    return 0;
}

int main(int argc, char *argv[]) {
    if (argc == 1) {
        show();
        return 0;
    }
    int day[3], time[3] = { 0, 0, 0 };
    if (argc > 3 || read_numbers(argv[1], '-', day, 3) != 3 || day[0] < 1970 || day[1] < 1 ||
        day[1] > 12 || day[2] < 1 || day[2] > days_in(day[0], day[1]) ||
        (argc == 3 && read_numbers(argv[2], ':', time, 3) < 2) || time[0] > 23 ||
        time[1] > 59 || time[2] > 59) {
        print_error("Usage: date [YEAR-MONTH-DAY [HOUR:MINUTE[:SECOND]]]\n");
        return 1;
    }
    unsigned long days = day[2] - 1;
    for (int year = 1970; year < day[0]; year++) days += 337 + days_in(year, 2);
    for (int month = 1; month < day[1]; month++) days += days_in(day[0], month);
    set_clock((days * 86400 + time[0] * 3600UL + time[1] * 60 + time[2]) * 1000000);
    show();
    return 0;
}
