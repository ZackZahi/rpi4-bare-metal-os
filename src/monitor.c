// monitor.c - A small console inside the kernel (see monitor.h)
//
// The normal shell is a program, user/sh.c. This one has only what a program
// can't do: tests of the kernel's own parts, which run in kernel mode. It also has
// ps and kill, for when the normal shell can't run.

#include "monitor.h"
#include "uart.h"
#include "timer.h"
#include "task.h"
#include "memory.h"
#include "mmu.h"
#include "smp.h"
#include "sync.h"
#include "usb.h"

#define LINE_MAX 128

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

static unsigned long parse_num(const char *s) {
    unsigned long val = 0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10 + (*s - '0');
        s++;
    }
    return val;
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

// ========== Commands ==========

static void cmd_help(void) {
    uart_puts("The kernel's own console. These run in kernel mode:\n");
    uart_puts("  spawn         Start 2 tasks that sleep and print (counter + spinner)\n");
    uart_puts("  mutex [off]   3 tasks share a counter, with or without a mutex\n");
    uart_puts("  queue         One task sends messages to another\n");
    uart_puts("  memtest       Start a task that tests kernel memory\n");
    uart_puts("  alloc N       Allocate N bytes\n");
    uart_puts("  pgalloc       Allocate a 4KB page\n");
    uart_puts("  pgfree A      Free the page at hex address A\n");
    uart_puts("  mmu           Show the MMU and cache configuration\n");
    uart_puts("  usb           List the USB devices\n");
    uart_puts("  ps            List all tasks\n");
    uart_puts("  kill ID       End a task\n");
    uart_puts("  exit          Go back to the normal shell\n");
}

static const char *state_name(task_state_t s) {
    switch (s) {
        case TASK_READY:   return "READY";
        case TASK_RUNNING: return "RUNNING";
        case TASK_BLOCKED: return "BLOCKED";
        case TASK_DEAD:    return "DEAD";
        default:           return "?";
    }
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

static void cmd_kill(const char *arg) {
    while (*arg == ' ') arg++;
    if (*arg == '\0') {
        uart_puts("Usage: kill <task_id>\n");
        return;
    }
    unsigned long id = parse_num(arg);
    if (id == 0) {
        uart_puts("Can't kill task 0, the kernel's own\n");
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

static void process_command(const char *cmd) {
    if (str_eq(cmd, "help"))    { cmd_help(); return; }
    if (str_eq(cmd, "ps"))      { cmd_ps(); return; }
    if (str_eq(cmd, "mmu"))     { mmu_dump_config(); return; }
    if (str_eq(cmd, "usb"))     { usb_print_devices(); return; }
    if (str_eq(cmd, "mutex"))     { cmd_mutex(1); return; }
    if (str_eq(cmd, "mutex off")) { cmd_mutex(0); return; }
    if (str_eq(cmd, "queue"))     { cmd_queue(); return; }

    if (str_eq(cmd, "spawn")) {
        uart_puts("Spawning 'counter' and 'spinner'...\n");
        task_create(task_counter, "counter");
        task_create(task_spinner, "spinner");
        return;
    }

    if (str_eq(cmd, "memtest")) {
        uart_puts("Spawning 'memtest'...\n");
        task_create(task_memtest, "memtest");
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

    uart_puts("Unknown: ");
    uart_puts(cmd);
    uart_puts("  (try 'help')\n");
}

void monitor_run(void) {
    char line[LINE_MAX];
    uart_puts("This is the kernel's own console. Type 'help' for commands, or 'exit'\n"
              "to go back to the normal shell.\n");
    while (1) {
        uart_puts("kernel> ");
        uart_gets(line, LINE_MAX);
        const char *cmd = line;
        while (*cmd == ' ') cmd++;
        if (*cmd == '\0') continue;
        if (str_eq(cmd, "exit")) return;
        process_command(cmd);
    }
}
