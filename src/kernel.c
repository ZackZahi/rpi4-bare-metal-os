// kernel.c - Raspberry Pi 4 Bare Metal OS
// Features: Enhanced shell with history, tab completion, kill, top

#include "uart.h"
#include "timer.h"
#include "gic.h"
#include "task.h"
#include "memory.h"
#include "mmu.h"
#include "fs.h"
#include "smp.h"
#include "sync.h"
#include "syscall.h"
#include "tar.h"

static volatile int scheduler_enabled = 0;

// ========== IRQ Handler ==========

// One 4KB stack per core, used by irq_entry in vectors.S
unsigned char irq_stacks[NUM_CORES][4096] __attribute__((aligned(16)));

unsigned long irq_handler_c(unsigned long sp) {
    int tick = 0;

    // Handle everything that is pending on this core
    while (1) {
        unsigned int ack = gic_get_interrupt();
        if (GIC_INT_ID(ack) >= GIC_SPURIOUS) break;
        // GIC_SGI_RESCHEDULE needs no work here: it only gets us to
        // schedule_irq() below
        if (GIC_INT_ID(ack) == GIC_TIMER)
            tick |= timer_handle_irq();
        else if (GIC_INT_ID(ack) == GIC_UART)
            uart_handle_irq();
        gic_end_interrupt(ack);
    }

    if (tick)
        smp_get_core_info(smp_core_id())->ticks++;

    if (scheduler_enabled)
        sp = schedule_irq(sp, tick);

    return sp;
}

// ========== Fatal Exceptions ==========

// One 4KB stack per core, used by fatal_entry in vectors.S
unsigned char fatal_stacks[NUM_CORES][4096] __attribute__((aligned(16)));

static const char *exception_name(unsigned long ec) {
    switch (ec) {
        case 0x00: return "undefined instruction";
        case 0x07: return "FP/SIMD access trapped";
        case 0x20:
        case 0x21: return "instruction abort";
        case 0x22: return "PC alignment fault";
        case 0x24:
        case 0x25: return "data abort";
        case 0x26: return "SP alignment fault";
        default:   return "other";
    }
}

// Called from vectors.S; the core halts when this returns
void fatal_exception_c(unsigned long vector, unsigned long sp, unsigned long lr) {
    static const char *kinds[] = { "Synchronous", "IRQ", "FIQ", "SError" };
    static volatile int in_fatal[NUM_CORES];
    unsigned int core = smp_core_id();
    unsigned long esr, elr, far, spsr;

    // If the report itself faults, stop instead of looping
    if (in_fatal[core]) {
        uart_lock_abandon();
        return;
    }
    in_fatal[core] = 1;
    smp_get_core_info(core)->online = 0;
    uart_lock();

    asm volatile("mrs %0, esr_el1"  : "=r"(esr));
    asm volatile("mrs %0, elr_el1"  : "=r"(elr));
    asm volatile("mrs %0, far_el1"  : "=r"(far));
    asm volatile("mrs %0, spsr_el1" : "=r"(spsr));

    uart_puts("\n\n*** FATAL EXCEPTION on core ");
    uart_put_dec(core);
    uart_puts(" ***\n  Type: ");
    uart_puts(kinds[vector & 3]);
    if ((vector & 3) == 0) {
        uart_puts(", ");
        uart_puts(exception_name((esr >> 26) & 0x3F));
    }
    uart_puts(" (vector ");
    uart_put_dec(vector);
    uart_puts(")\n  ESR:  ");
    uart_put_hex(esr);
    uart_puts("\n  ELR:  ");
    uart_put_hex(elr);
    uart_puts("\n  FAR:  ");
    uart_put_hex(far);
    uart_puts("\n  SPSR: ");
    uart_put_hex(spsr);
    uart_puts("\n  SP:   ");
    uart_put_hex(sp);
    uart_puts("\n  LR:   ");
    uart_put_hex(lr);
    uart_puts("\nCore halted.\n");
    uart_lock_abandon();
}

// ========== String Utilities ==========

static int str_eq(const char *s1, const char *s2) {
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *s1 == *s2;
}

static int str_neq(const char *s1, const char *s2, int n) {
    while (n > 0 && *s1 && (*s1 == *s2)) { s1++; s2++; n--; }
    if (n == 0) return 0;
    return *(unsigned char *)s1 - *(unsigned char *)s2;
}

static int str_len(const char *s) {
    int len = 0;
    while (*s++) len++;
    return len;
}

static void str_cpy(char *dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = '\0';
}

static unsigned long parse_num(const char *s) {
    unsigned long val = 0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10 + (*s - '0');
        s++;
    }
    return val;
}

// ========== Shell: Command History ==========

#define HISTORY_SIZE 16
#define LINE_MAX     128

static char history[HISTORY_SIZE][LINE_MAX];
static int history_count = 0;    // Total commands stored
static int history_write = 0;    // Next write position (circular)

static void history_add(const char *cmd) {
    if (cmd[0] == '\0') return;  // Don't store empty commands

    // Don't store duplicate of last command
    if (history_count > 0) {
        int last = (history_write - 1 + HISTORY_SIZE) % HISTORY_SIZE;
        if (str_eq(history[last], cmd)) return;
    }

    str_cpy(history[history_write], cmd);
    history_write = (history_write + 1) % HISTORY_SIZE;
    if (history_count < HISTORY_SIZE)
        history_count++;
}

static const char *history_get(int index) {
    // index 0 = most recent, 1 = one before that, etc.
    if (index < 0 || index >= history_count) return 0;
    int pos = (history_write - 1 - index + HISTORY_SIZE * 2) % HISTORY_SIZE;
    return history[pos];
}

// ========== Shell: Tab Completion ==========

// Print the current shell prompt (used by tab complete, Ctrl+L, top)
static void print_prompt(void) {
    char path[FS_PATH_MAX];
    fs_get_path(fs_get_cwd(), path, FS_PATH_MAX);
    uart_puts("rpi4:");
    uart_puts(path);
    uart_puts("> ");
}

static const char *commands[] = {
    "help", "time", "info", "clear", "ps", "spawn", "memtest",
    "mem", "alloc", "pgalloc", "pgfree", "kill", "top", "history", "mmu",
    "ls", "cd", "pwd", "mkdir", "rmdir", "touch", "cat", "write", "rm", "cpus", "burn",
    "sleep", "mutex", "queue", "run", "procs", "fault",
    0
};

static void tab_complete(char *buf, int *pos) {
    if (*pos == 0) return;

    // Find all matching commands
    const char *match = 0;
    int match_count = 0;

    for (int i = 0; commands[i]; i++) {
        int ok = 1;
        for (int j = 0; j < *pos; j++) {
            if (commands[i][j] != buf[j]) { ok = 0; break; }
            if (commands[i][j] == '\0') { ok = 0; break; }
        }
        if (ok) {
            match = commands[i];
            match_count++;
        }
    }

    if (match_count == 1) {
        // Complete the command
        int mlen = str_len(match);
        for (int i = *pos; i < mlen && i < LINE_MAX - 2; i++) {
            buf[i] = match[i];
            uart_putc(match[i]);
            (*pos)++;
        }
        // Add a space after completion
        if (*pos < LINE_MAX - 1) {
            buf[*pos] = ' ';
            uart_putc(' ');
            (*pos)++;
        }
    } else if (match_count > 1) {
        // Show all matches
        uart_puts("\n");
        for (int i = 0; commands[i]; i++) {
            int ok = 1;
            for (int j = 0; j < *pos; j++) {
                if (commands[i][j] != buf[j]) { ok = 0; break; }
                if (commands[i][j] == '\0') { ok = 0; break; }
            }
            if (ok) {
                uart_puts("  ");
                uart_puts(commands[i]);
                uart_puts("\n");
            }
        }
        // Reprint prompt and current input
        print_prompt();
        for (int i = 0; i < *pos; i++)
            uart_putc(buf[i]);
    }
}

// ========== Shell: Line Editor ==========

static void shell_readline(char *buf) {
    int pos = 0;
    int hist_idx = -1;  // -1 = not browsing history
    char saved[LINE_MAX];  // Save current input when browsing history
    saved[0] = '\0';

    buf[0] = '\0';

    while (1) {
        unsigned char c = uart_getc();

        // ---- Enter ----
        if (c == '\r' || c == '\n') {
            buf[pos] = '\0';
            uart_puts("\n");
            history_add(buf);
            return;
        }

        // ---- Backspace ----
        if (c == 0x7F || c == 0x08) {
            if (pos > 0) {
                pos--;
                uart_puts("\b \b");
            }
            continue;
        }

        // ---- Ctrl+C ----
        if (c == 0x03) {
            uart_puts("^C\n");
            buf[0] = '\0';
            return;
        }

        // ---- Ctrl+U (clear line) ----
        if (c == 0x15) {
            while (pos > 0) {
                uart_puts("\b \b");
                pos--;
            }
            continue;
        }

        // ---- Ctrl+A (home) ----
        if (c == 0x01) {
            while (pos > 0) {
                uart_putc('\b');
                pos--;
            }
            continue;
        }

        // ---- Ctrl+E (end - already at end in this simple impl) ----
        if (c == 0x05) {
            continue;
        }

        // ---- Ctrl+L (clear screen, reprint prompt) ----
        if (c == 0x0C) {
            uart_puts("\033[2J\033[H");
            print_prompt();
            for (int i = 0; i < pos; i++)
                uart_putc(buf[i]);
            continue;
        }

        // ---- Tab ----
        if (c == '\t') {
            tab_complete(buf, &pos);
            continue;
        }

        // ---- Escape sequence (arrows) ----
        if (c == 0x1B) {
            // Read next two bytes of escape sequence
            unsigned char seq1 = uart_getc();
            if (seq1 != '[') continue;  // Not a CSI sequence
            unsigned char seq2 = uart_getc();

            if (seq2 == 'A') {
                // ---- Up arrow: previous command ----
                int new_idx = hist_idx + 1;
                const char *h = history_get(new_idx);
                if (h) {
                    // Save current input if first time browsing
                    if (hist_idx == -1) {
                        for (int i = 0; i < pos; i++) saved[i] = buf[i];
                        saved[pos] = '\0';
                    }
                    hist_idx = new_idx;
                    // Erase current line
                    while (pos > 0) { uart_puts("\b \b"); pos--; }
                    // Copy history entry
                    str_cpy(buf, h);
                    pos = str_len(buf);
                    for (int i = 0; i < pos; i++) uart_putc(buf[i]);
                }
            } else if (seq2 == 'B') {
                // ---- Down arrow: next command ----
                if (hist_idx > 0) {
                    hist_idx--;
                    const char *h = history_get(hist_idx);
                    while (pos > 0) { uart_puts("\b \b"); pos--; }
                    if (h) {
                        str_cpy(buf, h);
                        pos = str_len(buf);
                        for (int i = 0; i < pos; i++) uart_putc(buf[i]);
                    }
                } else if (hist_idx == 0) {
                    // Restore saved input
                    hist_idx = -1;
                    while (pos > 0) { uart_puts("\b \b"); pos--; }
                    str_cpy(buf, saved);
                    pos = str_len(buf);
                    for (int i = 0; i < pos; i++) uart_putc(buf[i]);
                }
            }
            // Ignore other escape sequences (left/right arrows, etc.)
            continue;
        }

        // ---- Printable characters ----
        if (c >= 32 && c < 127 && pos < LINE_MAX - 1) {
            buf[pos++] = c;
            uart_putc(c);
        }
    }
}

// ========== Demo Tasks ==========

static void task_counter(void) {
    for (int i = 1; i <= 5; i++) {
        uart_lock();    // Keep the line in one piece
        uart_puts("[counter] ");
        uart_put_dec(i);
        uart_puts("/5 on core ");
        uart_put_dec(smp_core_id());
        uart_puts("\n");
        uart_unlock();
        task_sleep(1000);
    }
    uart_puts("[counter] finished\n");
}

static void task_spinner(void) {
    const char spin[] = "|/-\\";
    for (int i = 0; i < 20; i++) {
        uart_lock();
        uart_puts("[spinner] ");
        uart_putc(spin[i % 4]);
        uart_puts(" on core ");
        uart_put_dec(smp_core_id());
        uart_puts("\n");
        uart_unlock();
        task_sleep(500);
    }
    uart_puts("[spinner] finished\n");
}

// Pure CPU work, to show tasks running in parallel
static void task_burn(void) {
    unsigned long start = timer_get_ticks();
    unsigned int first_core = smp_core_id();

    for (volatile unsigned long i = 0; i < 300000000UL; i++) { }

    unsigned long ms = (timer_get_ticks() - start) / (timer_get_frequency() / 1000);
    uart_lock();
    uart_puts("[burn] task ");
    uart_put_dec(get_current_task()->id);
    uart_puts(" started on core ");
    uart_put_dec(first_core);
    uart_puts(", finished on core ");
    uart_put_dec(smp_core_id());
    uart_puts(" after ");
    uart_put_dec(ms);
    uart_puts(" ms\n");
    uart_unlock();
}

// ---- Mutex demo: 3 tasks add to one counter ----

#define ADDERS      3
#define ADDS_EACH   50

static mutex_t adder_mutex = MUTEX_INIT;
static int adders_use_mutex;
static volatile int adder_total;
static int adders_done;
static mutex_t adders_done_mutex = MUTEX_INIT;

static void task_adder(void) {
    for (int i = 0; i < ADDS_EACH; i++) {
        if (adders_use_mutex) mutex_lock(&adder_mutex);
        // Read, take a while, write back. If another task changes the total
        // in between, its change is lost.
        int value = adder_total;
        task_sleep(1);
        adder_total = value + 1;
        if (adders_use_mutex) mutex_unlock(&adder_mutex);
    }

    mutex_lock(&adders_done_mutex);
    int last = (++adders_done == ADDERS);
    mutex_unlock(&adders_done_mutex);
    if (last) {
        uart_lock();
        uart_puts("[adder] total is ");
        uart_put_dec(adder_total);
        uart_puts(", should be ");
        uart_put_dec(ADDERS * ADDS_EACH);
        uart_puts("\n");
        uart_unlock();
    }
}

// ---- Message queue demo: one task sends, another prints ----

typedef struct {
    int number;                 // 0 = no more messages
    unsigned long sent_at;
} demo_msg_t;

static msgq_t demo_queue;
static demo_msg_t demo_queue_buffer[4];

static void task_sender(void) {
    demo_msg_t msg;
    for (int i = 1; i <= 5; i++) {
        task_sleep(300);
        msg.number = i;
        msg.sent_at = timer_get_ticks();
        msgq_send(&demo_queue, &msg);
    }
    msg.number = 0;
    msgq_send(&demo_queue, &msg);
}

static void task_receiver(void) {
    demo_msg_t msg;
    while (1) {
        msgq_receive(&demo_queue, &msg);
        if (msg.number == 0) break;
        unsigned long us = (timer_get_ticks() - msg.sent_at) * 1000 /
                           (timer_get_frequency() / 1000);
        uart_lock();
        uart_puts("[receiver] message ");
        uart_put_dec(msg.number);
        uart_puts(" arrived after ");
        uart_put_dec(us);
        uart_puts(" us on core ");
        uart_put_dec(smp_core_id());
        uart_puts("\n");
        uart_unlock();
    }
    uart_puts("[receiver] finished\n");
}

static void task_memtest(void) {
    uart_puts("[memtest] Allocating buffers...\n");

    volatile char *buf1 = (volatile char *)kmalloc(64);
    volatile char *buf2 = (volatile char *)kmalloc(256);
    volatile char *buf3 = (volatile char *)kmalloc(1024);

    if (buf1 && buf2 && buf3) {
        for (int i = 0; i < 64; i++) buf1[i] = 'A';
        for (int i = 0; i < 256; i++) buf2[i] = 'B';
        for (int i = 0; i < 1024; i++) buf3[i] = 'C';

        uart_lock();
        uart_puts("[memtest] Verifying: ");
        uart_putc(buf1[0]); uart_putc(buf2[0]); uart_putc(buf3[0]);
        uart_puts(" (expect ABC)\n");
        uart_unlock();

        task_sleep(2000);

        kfree((void *)buf1);
        kfree((void *)buf2);
        kfree((void *)buf3);

        void *page = page_alloc();
        if (page) {
            volatile char *p = (volatile char *)page;
            for (int i = 0; i < 4096; i++) p[i] = 'X';
            uart_puts("[memtest] Page write OK\n");
            page_free(page);
        }
    } else {
        uart_puts("[memtest] Allocation failed!\n");
    }

    uart_lock();
    uart_puts("[memtest] Done. Free: ");
    uart_put_dec(memory_get_free_pages());
    uart_puts(" pages\n");
    uart_unlock();
}

// ========== Command Processor ==========

static const char *state_name(task_state_t s) {
    switch (s) {
        case TASK_READY:   return "READY";
        case TASK_RUNNING: return "RUNNING";
        case TASK_BLOCKED: return "BLOCKED";
        case TASK_DEAD:    return "DEAD";
        default:           return "?";
    }
}

static void put_dec_padded(unsigned long val, int width) {
    uart_put_dec(val);
    int len = 1;
    while (val >= 10) { val /= 10; len++; }
    for (; len < width; len++) uart_putc(' ');
}

static void cmd_help(void) {
    uart_puts("Available commands:\n");
    uart_puts("  help          Show this help message\n");
    uart_puts("  time          Show current tick count\n");
    uart_puts("  info          Show system information\n");
    uart_puts("  clear         Clear screen\n");
    uart_puts("  ps            List all tasks\n");
    uart_puts("  spawn         Launch demo tasks (counter + spinner)\n");
    uart_puts("  burn          Launch 3 CPU-heavy tasks that run in parallel\n");
    uart_puts("  sleep MS      Sleep, then show how long it really took\n");
    uart_puts("  mutex [off]   3 tasks share a counter, with or without a mutex\n");
    uart_puts("  queue         One task sends messages to another\n");
    uart_puts("  run           List the programs in /bin\n");
    uart_puts("  run NAME ...  Run a program, with arguments. Add & to not wait for it\n");
    uart_puts("  procs         2 processes use the same address without a clash\n");
    uart_puts("  fault         A process uses memory it doesn't have and is stopped\n");
    uart_puts("  kill ID       Terminate a task by ID\n");
    uart_puts("  top           Live task monitor (any key to exit)\n");
    uart_puts("  memtest       Launch memory test task\n");
    uart_puts("  mem           Show memory statistics\n");
    uart_puts("  alloc N       Allocate N bytes\n");
    uart_puts("  pgalloc       Allocate a 4KB page\n");
    uart_puts("  pgfree A      Free page at hex address A\n");
    uart_puts("  mmu           Show MMU/cache configuration\n");
    uart_puts("  cpus          Show per-core status\n");
    uart_puts("  history       Show command history\n");
    uart_puts("\nFilesystem:\n");
    uart_puts("  ls [path]     List directory contents\n");
    uart_puts("  cd [path]     Change directory (cd .. to go up)\n");
    uart_puts("  pwd           Print working directory\n");
    uart_puts("  mkdir PATH    Create directory\n");
    uart_puts("  rmdir PATH    Remove empty directory\n");
    uart_puts("  touch PATH    Create empty file\n");
    uart_puts("  cat PATH      Show file contents\n");
    uart_puts("  write PATH    Write text to file (interactive)\n");
    uart_puts("  rm PATH       Remove file\n");
    uart_puts("\nShell features:\n");
    uart_puts("  Up/Down       Browse command history\n");
    uart_puts("  Tab           Auto-complete commands\n");
    uart_puts("  Ctrl+C        Cancel current input, or stop the program that runs\n");
    uart_puts("  Ctrl+\\        Stop the program that runs, even if it ignores Ctrl+C\n");
    uart_puts("  Ctrl+U        Clear current line\n");
    uart_puts("  Ctrl+L        Clear screen\n");
}

static void cmd_ps(void) {
    task_t *pool = get_task_pool();
    uart_puts("ID  NAME            STATE       CORE  WAITING FOR\n");
    uart_puts("--  ----            -----       ----  -----------\n");
    for (int i = 0; i < MAX_TASKS; i++) {
        if (pool[i].state == TASK_DEAD && pool[i].name[0] == '\0') continue;
        if (pool[i].state == TASK_DEAD && i != 0) continue;
        uart_lock();
        uart_put_dec(pool[i].id);
        if (pool[i].id < 10) uart_puts("   ");
        else uart_puts("  ");
        uart_puts(pool[i].name);
        int len = str_len(pool[i].name);
        for (int j = len; j < 16; j++) uart_putc(' ');
        // Other cores can change these while we print, so read them once
        task_state_t st = pool[i].state;
        int cpu = pool[i].cpu;
        uart_puts(state_name(st));
        for (int j = str_len(state_name(st)); j < 12; j++) uart_putc(' ');
        if (cpu >= 0) uart_put_dec(cpu);
        else          uart_putc('-');
        if (st == TASK_BLOCKED) {
            uart_puts("     ");
            uart_puts(pool[i].waiting_for);
        }
        if (&pool[i] == get_current_task()) uart_puts(" <-- current");
        uart_puts("\n");
        uart_unlock();
    }
}

static void cmd_top(void) {
    uart_puts("Live task monitor (press any key to exit)\n\n");

    while (1) {
        // Check for keypress to exit
        int c = uart_getc_nonblock();
        if (c >= 0) break;

        // Move cursor to top-left of task area
        uart_puts("\033[3;1H");  // Row 3 (after header lines)
        uart_puts("\033[J");     // Clear from cursor to end of screen

        task_t *pool = get_task_pool();
        uart_puts("ID  NAME            STATE       CORE  WAITING FOR\n");
        uart_puts("--  ----            -----       ----  -----------\n");

        int active = 0;
        for (int i = 0; i < MAX_TASKS; i++) {
            if (pool[i].state == TASK_DEAD && pool[i].name[0] == '\0') continue;
            if (pool[i].state == TASK_DEAD && i != 0) continue;

            uart_lock();
            uart_put_dec(pool[i].id);
            if (pool[i].id < 10) uart_puts("   ");
            else uart_puts("  ");
            uart_puts(pool[i].name);
            int len = str_len(pool[i].name);
            for (int j = len; j < 16; j++) uart_putc(' ');
            // Other cores can change these while we print, so read them once
            task_state_t st = pool[i].state;
            int cpu = pool[i].cpu;
            uart_puts(state_name(st));

            // Pad state column
            int slen = str_len(state_name(st));
            for (int j = slen; j < 12; j++) uart_putc(' ');

            if (cpu >= 0) uart_put_dec(cpu);
            else          uart_putc('-');
            uart_puts("     ");

            if (st == TASK_BLOCKED) {
                uart_puts(pool[i].waiting_for);
                long left = (long)(pool[i].sleep_until - timer_get_ticks());
                if (str_eq(pool[i].waiting_for, "sleep") && left > 0) {
                    uart_puts(", ");
                    uart_put_dec(left / (timer_get_frequency() / 1000));
                    uart_puts(" ms left");
                }
            }

            if (&pool[i] == get_current_task()) uart_puts(" *");
            uart_puts("\n");
            uart_unlock();
            active++;
        }

        uart_puts("\nUptime: ");
        uart_put_dec(timer_get_tick_count() / 10);
        uart_puts("s  Tasks: ");
        uart_put_dec(active);
        uart_puts("/");
        uart_put_dec(MAX_TASKS);
        uart_puts("  Free mem: ");
        uart_put_dec(memory_get_free_pages());
        uart_puts(" pages\n");

        // Wait ~500ms before refresh, leaving the core to other tasks
        for (int i = 0; i < 10; i++) {
            task_sleep(50);
            if (uart_getc_nonblock() >= 0) goto top_done;
        }
    }

top_done:
    uart_puts("\033[2J\033[H");  // Clear screen
}

static void cmd_kill(const char *arg) {
    while (*arg == ' ') arg++;
    if (*arg == '\0') {
        uart_puts("Usage: kill <task_id>\n");
        return;
    }
    unsigned long id = parse_num(arg);
    if (id == 0) {
        uart_puts("Cannot kill the shell (task 0)\n");
        return;
    }

    // Find the task name before killing
    task_t *pool = get_task_pool();
    const char *name = 0;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (pool[i].id == (unsigned int)id && pool[i].state != TASK_DEAD) {
            name = pool[i].name;
            break;
        }
    }

    int result = task_kill((unsigned int)id);
    if (result == 1) {
        uart_puts("Task ");
        uart_put_dec(id);
        uart_puts(" has a mutex locked and will stop when it unlocks it\n");
    } else if (result == 0) {
        uart_puts("Killed task ");
        uart_put_dec(id);
        if (name) {
            uart_puts(" (");
            uart_puts(name);
            uart_puts(")");
        }
        uart_puts("\n");
    } else {
        uart_puts("Task ");
        uart_put_dec(id);
        uart_puts(" not found or cannot be killed\n");
    }
}

static int is_running(const char *name) {
    task_t *pool = get_task_pool();
    for (int i = 0; i < MAX_TASKS; i++)
        if (pool[i].state != TASK_DEAD && str_eq(pool[i].name, name)) {
            uart_puts("Still running from last time (see 'ps' and 'kill')\n");
            return 1;
        }
    return 0;
}

// Split a command into words, in place. Text in double quotes stays together,
// without the quotes. words needs room for half as many words as the command has
// characters, plus one.
static int split_words(char *s, const char *words[]) {
    int count = 0;
    while (1) {
        while (*s == ' ') s++;
        if (*s == '\0') return count;

        char *out = s;          // Quotes are left out, so this can fall behind s
        words[count++] = out;
        int quoted = 0;
        while (*s && (quoted || *s != ' ')) {
            if (*s == '"') quoted = !quoted;
            else           *out++ = *s;
            s++;
        }
        if (*s) s++;            // Before *out, which can be the same place
        *out = '\0';
    }
}

// Start a program and wait until it ends, or don't wait if the last word is "&".
// Like on Unix, a name without a '/' is a program in /bin, and anything else is
// the path of a file.
static void cmd_run(const char *command) {
    char line[LINE_MAX];
    const char *argv[LINE_MAX / 2 + 1];
    str_cpy(line, command);
    int argc = split_words(line, argv);

    int foreground = 1;
    if (argc > 0 && str_eq(argv[argc - 1], "&")) {
        foreground = 0;
        argc--;
    }
    if (argc == 0) {
        uart_puts("Programs in /bin:\n");
        fs_ls("/bin");
        return;
    }

    char path[LINE_MAX + 5];
    int has_slash = 0;
    for (const char *p = argv[0]; *p; p++)
        if (*p == '/') has_slash = 1;
    str_cpy(path, "/bin/");
    str_cpy(has_slash ? path : path + 5, argv[0]);

    const char *error;
    int id = process_create(path, argc, argv, foreground ? SPAWN_KEYBOARD : 0, &error);
    if (id < 0) {
        uart_lock();
        uart_puts("Can't run ");
        uart_puts(path);
        uart_puts(": ");
        uart_puts(error);
        uart_puts("\n");
        uart_unlock();
        return;
    }
    if (foreground) {
        process_wait_foreground();
        return;
    }
    // One line, or the new process's own output could end up inside it
    uart_lock();
    uart_puts("Started ");
    uart_puts(path);
    uart_puts(" as task ");
    uart_put_dec(id);
    uart_puts("\n");
    uart_unlock();
}

static void cmd_sleep(const char *arg) {
    unsigned long ms = parse_num(arg);
    if (ms == 0 || ms > 60000) {
        uart_puts("Usage: sleep <1-60000 milliseconds>\n");
        return;
    }
    unsigned long start = timer_get_ticks();
    task_sleep(ms);
    unsigned long us = (timer_get_ticks() - start) * 1000 / (timer_get_frequency() / 1000);
    uart_puts("Slept for ");
    uart_put_dec(us);
    uart_puts(" us\n");
}

static void cmd_mutex(int use_mutex) {
    if (is_running("adder")) return;
    adders_use_mutex = use_mutex;
    adder_total = 0;
    adders_done = 0;
    uart_puts("3 tasks each add 1 to a shared total 50 times, ");
    uart_puts(use_mutex ? "with a mutex...\n" : "without a mutex...\n");
    for (int i = 0; i < ADDERS; i++)
        task_create(task_adder, "adder");
}

static void cmd_queue(void) {
    if (is_running("sender") || is_running("receiver")) return;
    msgq_init(&demo_queue, demo_queue_buffer, sizeof(demo_msg_t), 4);
    task_create(task_receiver, "receiver");
    task_create(task_sender, "sender");
}

static void cmd_cat(const char *path) {
    char data[512];
    unsigned long offset = 0;
    char last = '\n';
    while (1) {
        long size = fs_read(path, offset, data, sizeof(data));
        if (size == FS_ERR_IS_DIR) {
            uart_puts("cat: is a directory\n");
            return;
        }
        if (size < 0) {
            uart_puts("cat: not found: ");
            uart_puts(path);
            uart_puts("\n");
            return;
        }
        if (size == 0) break;

        for (long i = 0; i < size; i++) {
            // Text has no zero bytes, but a program has them near the start
            if (data[i] == '\0') {
                uart_puts("cat: not a text file\n");
                return;
            }
        }
        for (long i = 0; i < size; i++) {
            if (data[i] == '\n') uart_putc('\r');
            uart_putc(data[i]);
        }
        last = data[size - 1];
        offset += size;
    }
    if (offset == 0)
        uart_puts("(empty)\n");
    else if (last != '\n')      // Add newline if content doesn't end with one
        uart_puts("\n");
}

static void cmd_history_show(void) {
    if (history_count == 0) {
        uart_puts("No command history\n");
        return;
    }
    for (int i = history_count - 1; i >= 0; i--) {
        const char *h = history_get(i);
        if (h) {
            uart_put_dec(history_count - i);
            uart_puts("  ");
            uart_puts(h);
            uart_puts("\n");
        }
    }
}

// Skip leading spaces and return pointer to argument
static const char *skip_arg(const char *cmd, int cmdlen) {
    const char *p = cmd + cmdlen;
    while (*p == ' ') p++;
    return p;
}

#define WRITE_MAX 4096      // Longest text that `write` accepts

static void cmd_write_interactive(const char *path) {
    if (!path || path[0] == '\0') {
        uart_puts("Usage: write <filename>\n");
        return;
    }

    // Create file if needed
    fs_node_t *file = fs_resolve(path);
    if (file && file->type == FS_DIR) {
        uart_puts("write: is a directory\n");
        return;
    }

    uart_puts("Enter text (Ctrl+D on empty line to finish):\n");

    // Read lines into a buffer
    char content[WRITE_MAX];
    int total = 0;

    while (total < WRITE_MAX - 2) {
        uart_puts("> ");
        // Read one line
        char line[256];
        int lpos = 0;
        while (1) {
            unsigned char c = uart_getc();
            if (c == 0x04) {  // Ctrl+D
                if (lpos == 0) {
                    uart_puts("\n");
                    goto done_writing;
                }
                continue;
            }
            if (c == '\r' || c == '\n') {
                line[lpos] = '\0';
                uart_puts("\n");
                break;
            }
            if ((c == 0x7F || c == 0x08) && lpos > 0) {
                lpos--;
                uart_puts("\b \b");
                continue;
            }
            if (c == 0x03) {  // Ctrl+C — abort
                uart_puts("^C\n");
                uart_puts("write: aborted\n");
                return;
            }
            if (c >= 32 && c < 127 && lpos < 255) {
                line[lpos++] = c;
                uart_putc(c);
            }
        }

        // Append line + newline to content
        for (int i = 0; line[i] && total < WRITE_MAX - 2; i++)
            content[total++] = line[i];
        if (total < WRITE_MAX - 2)
            content[total++] = '\n';
    }

done_writing:
    if (total > 0) {
        if (!fs_write(path, content, total)) return;
        uart_puts("Wrote ");
        uart_put_dec(total);
        uart_puts(" bytes to ");
        uart_puts(path);
        uart_puts("\n");
    } else {
        uart_puts("write: nothing written\n");
    }
}

static void process_command(char *cmd) {
    while (*cmd == ' ') cmd++;
    if (*cmd == '\0') return;

    if (str_eq(cmd, "help"))    { cmd_help(); return; }
    if (str_eq(cmd, "clear"))   { uart_puts("\033[2J\033[H"); return; }
    if (str_eq(cmd, "ps"))      { cmd_ps(); return; }
    if (str_eq(cmd, "top"))     { cmd_top(); return; }
    if (str_eq(cmd, "history")) { cmd_history_show(); return; }
    if (str_eq(cmd, "mmu"))     { mmu_dump_config(); return; }

    if (str_eq(cmd, "cpus")) {
        task_t *pool = get_task_pool();
        uart_puts("CORE  STATUS   TICKS     SWITCHES  TASK\n");
        uart_puts("----  ------   -----     --------  ----\n");
        for (int i = 0; i < NUM_CORES; i++) {
            core_info_t *ci = smp_get_core_info(i);
            uart_lock();
            uart_puts("  ");
            uart_put_dec(i);
            uart_puts("    ");
            if (ci->online) uart_puts("online   ");
            else            uart_puts("offline  ");
            put_dec_padded(ci->ticks, 10);
            put_dec_padded(ci->tasks_run, 10);
            const char *name = "idle";
            for (int t = 0; t < MAX_TASKS; t++)
                if (pool[t].cpu == i) name = pool[t].name;
            uart_puts(name);
            if ((unsigned int)i == smp_core_id()) uart_puts("  <-- you");
            uart_puts("\n");
            uart_unlock();
        }
        return;
    }

    if (str_eq(cmd, "time")) {
        unsigned long ticks = timer_get_tick_count();
        uart_puts("Uptime: ");
        uart_put_dec(ticks / 10);
        uart_puts(" seconds (");
        uart_put_dec(ticks);
        uart_puts(" ticks)\n");
        return;
    }

    if (str_eq(cmd, "info")) {
        uart_puts("Raspberry Pi 4 Bare Metal OS\n");
        uart_puts("CPU: ARM Cortex-A72 (ARMv8-A) x ");
        int online = 0;
        for (int i = 0; i < NUM_CORES; i++)
            if (smp_get_core_info(i)->online) online++;
        uart_put_dec(online);
        uart_puts(" cores\n");
        uart_puts("Timer: ");
        uart_put_dec(timer_get_frequency());
        uart_puts(" Hz\n");
        uart_puts("Scheduler: preemptive round-robin on all cores (100ms quantum)\n");
        uart_puts("Max tasks: ");
        uart_put_dec(MAX_TASKS);
        uart_puts("\n");
        uart_puts("Memory: ");
        uart_put_dec((memory_get_free_pages() * PAGE_SIZE) / (1024 * 1024));
        uart_puts(" MB free / ");
        uart_put_dec((memory_get_total_pages() * PAGE_SIZE) / (1024 * 1024));
        uart_puts(" MB total\n");
        return;
    }

    if (str_eq(cmd, "spawn")) {
        uart_puts("Spawning 'counter' and 'spinner'...\n");
        task_create(task_counter, "counter");
        task_create(task_spinner, "spinner");
        return;
    }

    if (str_eq(cmd, "burn")) {
        uart_puts("Spawning 3 CPU-heavy tasks (see 'cpus' and 'ps')...\n");
        for (int i = 0; i < 3; i++)
            task_create(task_burn, "burn");
        return;
    }

    if (str_neq(cmd, "sleep ", 6) == 0) { cmd_sleep(skip_arg(cmd, 5)); return; }
    if (str_eq(cmd, "mutex"))     { cmd_mutex(1); return; }
    if (str_eq(cmd, "mutex off")) { cmd_mutex(0); return; }
    if (str_eq(cmd, "queue"))     { cmd_queue(); return; }

    if (str_eq(cmd, "run") || str_neq(cmd, "run ", 4) == 0) {
        cmd_run(skip_arg(cmd, 3));
        return;
    }
    if (str_eq(cmd, "procs")) {
        uart_puts("2 processes each write a number at the same address...\n");
        for (int i = 0; i < 2; i++)
            cmd_run("private &");
        return;
    }
    if (str_eq(cmd, "fault")) {
        uart_puts("A process writes outside its memory...\n");
        cmd_run("fault");
        return;
    }

    if (str_eq(cmd, "memtest")) {
        uart_puts("Spawning 'memtest'...\n");
        task_create(task_memtest, "memtest");
        return;
    }

    if (str_eq(cmd, "mem")) {
        uart_puts("Total: ");
        uart_put_dec(memory_get_total_pages());
        uart_puts(" pages (");
        uart_put_dec((memory_get_total_pages() * PAGE_SIZE) / (1024 * 1024));
        uart_puts(" MB)  Used: ");
        uart_put_dec(memory_get_used_pages());
        uart_puts("  Free: ");
        uart_put_dec(memory_get_free_pages());
        uart_puts("\n");
        return;
    }

    if (str_neq(cmd, "alloc ", 6) == 0) {
        unsigned long size = parse_num(cmd + 6);
        if (size == 0) { uart_puts("Usage: alloc <size>\n"); return; }
        void *ptr = kmalloc(size);
        if (ptr) {
            uart_puts("Allocated ");
            uart_put_dec(size);
            uart_puts(" bytes at ");
            uart_put_hex((unsigned long)ptr);
            uart_puts("\n");
        } else {
            uart_puts("Allocation failed!\n");
        }
        return;
    }

    if (str_eq(cmd, "pgalloc")) {
        void *page = page_alloc();
        if (page) {
            uart_puts("Page at ");
            uart_put_hex((unsigned long)page);
            uart_puts("\n");
        } else {
            uart_puts("Page allocation failed!\n");
        }
        return;
    }

    if (str_neq(cmd, "pgfree ", 7) == 0) {
        const char *s = cmd + 7;
        while (*s == ' ') s++;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        unsigned long addr = 0;
        while (*s) {
            addr <<= 4;
            if (*s >= '0' && *s <= '9') addr |= (*s - '0');
            else if (*s >= 'a' && *s <= 'f') addr |= (*s - 'a' + 10);
            else if (*s >= 'A' && *s <= 'F') addr |= (*s - 'A' + 10);
            else break;
            s++;
        }
        if (addr == 0) { uart_puts("Usage: pgfree <hex_address>\n"); return; }
        page_free((void *)addr);
        uart_puts("Freed page at ");
        uart_put_hex(addr);
        uart_puts("\n");
        return;
    }

    if (str_neq(cmd, "kill ", 5) == 0) {
        cmd_kill(cmd + 5);
        return;
    }

    // ---- Filesystem commands ----

    if (str_eq(cmd, "ls")) {
        fs_ls(0);
        return;
    }
    if (str_neq(cmd, "ls ", 3) == 0) {
        fs_ls(skip_arg(cmd, 2));
        return;
    }

    if (str_eq(cmd, "pwd")) {
        char path[FS_PATH_MAX];
        fs_get_path(fs_get_cwd(), path, FS_PATH_MAX);
        uart_puts(path);
        uart_puts("\n");
        return;
    }

    if (str_eq(cmd, "cd")) {
        fs_chdir("/");
        return;
    }
    if (str_neq(cmd, "cd ", 3) == 0) {
        const char *arg = skip_arg(cmd, 2);
        fs_chdir(arg[0] ? arg : "/");
        return;
    }

    if (str_neq(cmd, "mkdir ", 6) == 0) {
        const char *arg = skip_arg(cmd, 5);
        if (arg[0] == '\0') uart_puts("Usage: mkdir <dirname>\n");
        else fs_mkdir(arg);
        return;
    }

    if (str_neq(cmd, "rmdir ", 6) == 0) {
        const char *arg = skip_arg(cmd, 5);
        if (arg[0] == '\0') uart_puts("Usage: rmdir <dirname>\n");
        else fs_rmdir(arg);
        return;
    }

    if (str_neq(cmd, "touch ", 6) == 0) {
        const char *arg = skip_arg(cmd, 5);
        if (arg[0] == '\0') uart_puts("Usage: touch <filename>\n");
        else fs_touch(arg);
        return;
    }

    if (str_neq(cmd, "cat ", 4) == 0) {
        const char *arg = skip_arg(cmd, 3);
        if (arg[0] == '\0') uart_puts("Usage: cat <filename>\n");
        else cmd_cat(arg);
        return;
    }

    if (str_neq(cmd, "write ", 6) == 0) {
        cmd_write_interactive(skip_arg(cmd, 5));
        return;
    }

    if (str_neq(cmd, "rm ", 3) == 0) {
        const char *arg = skip_arg(cmd, 2);
        if (arg[0] == '\0') uart_puts("Usage: rm <filename>\n");
        else fs_rm(arg);
        return;
    }

    uart_puts("Unknown: ");
    uart_puts(cmd);
    uart_puts("  (try 'help')\n");
}

// ========== Kernel Entry Point ==========

void kernel_main(void) {
    uart_init();

    uart_puts("\033[2J\033[H");
    uart_puts("\n");
    uart_puts("========================================\n");
    uart_puts("  Raspberry Pi 4 OS\n");
    uart_puts("========================================\n\n");

    uart_puts("Initializing memory...\n");
    memory_init();

    uart_puts("Initializing MMU...\n");
    mmu_init();

    uart_puts("Initializing filesystem...\n");
    fs_init();

    uart_puts("Setting up GIC...\n");
    gic_init();

    uart_puts("Timer: ");
    uart_put_dec(timer_get_frequency());
    uart_puts(" Hz\n");

    timer_init(100);
    gic_enable_interrupt(GIC_TIMER);
    gic_enable_interrupt(GIC_SGI_RESCHEDULE);
    gic_enable_timer_irq();

    uart_puts("Scheduler init...\n");
    scheduler_init();
    user_mode_init_core();
    scheduler_enabled = 1;

    uart_puts("Waking secondary cores...\n");
    smp_init();

    // Serial input. Any core can handle it, so keys still work if one is busy
    // printing or has crashed.
    uart_rx_init();
    gic_enable_interrupt(GIC_UART);
    gic_target_all_cores(GIC_UART);

    uart_puts("Enabling IRQs...\n");
    asm volatile("msr daifclr, #2");

    // The filesystem's mutex needs the scheduler, so this can't be earlier
    uart_puts("Unpacking programs.tar...\n");
    int files = tar_unpack((const void *)PROGRAMS_TAR_ADDR, PROGRAMS_TAR_MAX);
    if (files > 0) {
        uart_puts("  ");
        uart_put_dec(files);
        uart_puts(" files\n");
    } else {
        uart_puts("  Not found at ");
        uart_put_hex(PROGRAMS_TAR_ADDR);
        uart_puts(", so there are no programs to run\n");
    }

    uart_puts("\nReady! Type 'help' for commands.\n");
    uart_puts("Use Tab to complete, Up/Down for history.\n\n");

    char input_buffer[LINE_MAX];
    while (1) {
        print_prompt();
        shell_readline(input_buffer);
        process_command(input_buffer);
    }
}
