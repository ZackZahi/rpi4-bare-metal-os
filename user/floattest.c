// floattest.c - Tests that programs don't change each other's floating point numbers
//
// It starts copies of itself. Each puts its own numbers in all floating point registers,
// waits a while, and checks that they are still there. More copies than cores means that
// they have to share, so the kernel must save and load the registers all the time.

#include "user.h"

#define MAX_COPIES 12

typedef struct {
    unsigned long v[64];        // v0-v31, in two halves each
    unsigned long fpsr, fpcr;   // Status and settings
} __attribute__((aligned(16))) registers_t;

#define EACH_PAIR(op) \
    op " q0,  q1,  [x9, #0]\n"     op " q2,  q3,  [x9, #32]\n"  \
    op " q4,  q5,  [x9, #64]\n"    op " q6,  q7,  [x9, #96]\n"  \
    op " q8,  q9,  [x9, #128]\n"   op " q10, q11, [x9, #160]\n" \
    op " q12, q13, [x9, #192]\n"   op " q14, q15, [x9, #224]\n" \
    op " q16, q17, [x9, #256]\n"   op " q18, q19, [x9, #288]\n" \
    op " q20, q21, [x9, #320]\n"   op " q22, q23, [x9, #352]\n" \
    op " q24, q25, [x9, #384]\n"   op " q26, q27, [x9, #416]\n" \
    op " q28, q29, [x9, #448]\n"   op " q30, q31, [x9, #480]\n"

#define STORE(registers) \
    "mov x9, " registers "\n" EACH_PAIR("stp") \
    "mrs x10, fpsr\n mrs x11, fpcr\n add x9, x9, #512\n stp x10, x11, [x9]\n"

#define ALL_V "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", \
    "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", \
    "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31"

// Load all registers, make a system call, loop for a while, and store them again. This is
// one piece of assembly, so the compiler can't use the registers in between.
static void hold(const registers_t *in, registers_t *out, long call, long argument, long loops) {
    register long x8 asm("x8") = call;
    register long x0 asm("x0") = argument;
    asm volatile("mov x9, %[in]\n" EACH_PAIR("ldp")
                 "add x9, x9, #512\n"
                 "ldp x10, x11, [x9]\n"
                 "msr fpsr, x10\n"
                 "msr fpcr, x11\n"
                 "svc #0\n"
                 "1: subs %[loops], %[loops], #1\n"
                 "b.gt 1b\n"
                 STORE("%[out]")
                 "msr fpcr, xzr\n"      // The compiler expects the normal settings
                 : "+r"(x0), [loops] "+r"(loops)
                 : "r"(x8), [in] "r"(in), [out] "r"(out)
                 : "x1", "x2", "x3", "x9", "x10", "x11", "cc", "memory", ALL_V);
}

// Something that uses many digits, so a wrong one anywhere changes the result
static double calculate(void) {
    double total = 0;
    for (int i = 1; i <= 300; i++)
        total += sin(i) * exp(cos(i)) / sqrt(i) + log(i);
    return total;
}

static int test(unsigned long ms) {
    static registers_t in, out;
    system_info_t info;
    double first = calculate();
    unsigned long seed = getpid();

    system_info(&info);
    unsigned long end = info.uptime + ms * 1000;
    int rounds = 0;
    for (; info.uptime < end; rounds++) {
        for (int i = 0; i < 64; i++) {
            seed = seed * 6364136223846793005UL + 1442695040888963407UL;
            in.v[i] = seed;
        }
        in.fpsr = seed >> 40 & 0x1F;            // Which errors there were
        in.fpcr = (seed >> 50 & 3) << 22;       // How to round
        // Sometimes another program gets the core because we let it, and sometimes
        // because our turn is over
        switch (rounds % 4) {
            case 0: hold(&in, &out, SYS_GETPID, 0, seed >> 42); break;
            case 1: hold(&in, &out, SYS_YIELD, 0, 0); break;
            case 2: hold(&in, &out, SYS_SLEEP, 1, 0); break;
            case 3: hold(&in, &out, SYS_YIELD, 0, seed >> 48); break;
        }
        for (int i = 0; i < 64; i++) {
            if (in.v[i] == out.v[i]) continue;
            print_error("[floattest %d] v%d changed from %p to %p\n", getpid(), i / 2,
                        (void *)in.v[i], (void *)out.v[i]);
            return 1;
        }
        if (in.fpsr != out.fpsr || in.fpcr != out.fpcr) {
            print_error("[floattest %d] the status or settings changed\n", getpid());
            return 1;
        }
        double again = calculate();
        if (again != first) {
            print_error("[floattest %d] got %.17f first and %.17f now\n", getpid(), first, again);
            return 1;
        }
        system_info(&info);
    }
    printf("[floattest %d] checked %d times\n", getpid(), rounds);
    return 0;
}

int main(int argc, char *argv[]) {
    // First, before anything here uses them. What another program left behind is none
    // of our business.
    registers_t start;
    asm volatile(STORE("%0") :: "r"(&start) : "x9", "x10", "x11", "memory");
    for (unsigned int i = 0; i < sizeof(start) / sizeof(long); i++) {
        if (((unsigned long *)&start)[i] == 0) continue;
        print_error("[floattest %d] the registers weren't empty at the start\n", getpid());
        return 1;
    }

    int copies = argc > 1 ? parse_number(argv[1]) : 8;
    int seconds = argc > 2 ? parse_number(argv[2]) : 5;
    if (copies == 0 || copies > MAX_COPIES || seconds == 0 || seconds > 3600) {
        print_error("Usage: floattest [PROGRAMS [SECONDS]], with up to %d programs\n", MAX_COPIES);
        return 1;
    }
    if (argc > 3) return test(seconds * 1000UL);

    char *copy[] = { argv[0], "1", argc > 2 ? argv[2] : "5", "copy", 0 };
    int failed = 0;
    for (int i = 0; i < copies; i++) {
        // They share the keyboard, so that Ctrl+C stops all of them
        int id = spawn_named(copy, SPAWN_KEYBOARD | SPAWN_JOIN);
        if (id >= 0) continue;
        print_error("floattest: can't start a copy: %s\n", error_text(id));
        failed = 1;
    }
    process_end_t end;
    while (wait(WAIT_ANY, &end, 0) > 0)
        if (end.reason != END_EXIT || end.code != 0) failed = 1;
    printf(failed ? "Something went wrong\n" : "No number changed\n");
    return failed;
}
