// mmu.c - AArch64 MMU setup for Raspberry Pi 4
//
// Identity mapping: virtual address == physical address
// Uses 4KB granule with 2MB block descriptors at level 2.
// This is the kernel's part. Private memory for processes is in vm.c.
//
// Translation: VA → L0 table → L1 table → L2 block (2MB)
//
// Memory map:
//   0x00000000 - 0x3FFFFFFF  : RAM (1GB) — Normal, cacheable
//     The screen is near the end of that, and not cacheable (screen.c)
//   0x40000000 - 0xFBFFFFFF  : RAM, as far as the board has it. The rest is unmapped
//   0xFC000000 - 0xFFFFFFFF  : Peripherals — Device memory
//     0xFE000000 : BCM2711 peripherals (UART, GPIO, etc.)
//     0xFF800000 : ARM Local peripherals (timer IRQ routing)
//     0xFF840000 : GIC-400
//   0x100000000+             : RAM, on boards with 8GB
//
// Page table structure (4KB granule, 48-bit VA):
//   L0: 512 entries, each covers 512GB — we use entry 0
//   L1: 512 entries, each covers 1GB  — entries 0 and 3 point to L2 tables, the
//       other GBs of RAM are block descriptors
//   L2: 512 entries, each covers 2MB  — block descriptors
//
// We need:
//   1 x L0 table (4KB)
//   1 x L1 table (4KB)
//   1 x L2 table for RAM region   (4KB) — maps 0x00000000-0x3FFFFFFF
//   1 x L2 table for device region (4KB) — maps 0xC0000000-0xFFFFFFFF,
//     where the first part is RAM on boards with 4GB or more
// Total: 16KB of page tables

#include "mmu.h"
#include "memory.h"
#include "screen.h"
#include "uart.h"

#define GB              (1UL << 30)
#define BLOCK_SIZE      (2UL * 1024 * 1024)
#define DEVICES_START   0xFC000000UL

// Convenience macros for block descriptors
#define BLOCK_DEVICE    (PT_VALID | PT_BLOCK | PT_AF | PT_ATTR(MT_DEVICE) | PT_OSH | PT_AP_RW_EL1 | PT_PXN | PT_UXN)
#define BLOCK_NORMAL    (PT_VALID | PT_BLOCK | PT_AF | PT_ATTR(MT_NORMAL) | PT_ISH | PT_AP_RW_EL1 | PT_UXN)
#define BLOCK_UNCACHED  (PT_VALID | PT_BLOCK | PT_AF | PT_ATTR(MT_UNCACHED) | PT_ISH | PT_AP_RW_EL1 | PT_PXN | PT_UXN)

// ---- Page tables (16KB-aligned, in BSS) ----
// Using __attribute__((aligned)) puts them in BSS with proper alignment

static unsigned long l0_table[512] __attribute__((aligned(4096)));
static unsigned long l1_table[512] __attribute__((aligned(4096)));
static unsigned long l2_ram_table[512] __attribute__((aligned(4096)));
static unsigned long l2_dev_table[512] __attribute__((aligned(4096)));

static int mmu_enabled = 0;

// ---- MMU initialization ----

// Map RAM above the first GB. That one is always mapped, with the graphics
// processor's part.
static void map_high_ram(unsigned long start, unsigned long end) {
    for (unsigned long phys = start < GB ? GB : start; phys < end; ) {
        if (phys / GB == 3) {       // Shared with the devices
            l2_dev_table[(phys - 3 * GB) / BLOCK_SIZE] = phys | BLOCK_NORMAL;
            phys += BLOCK_SIZE;
        } else {
            l1_table[phys / GB] = phys | BLOCK_NORMAL;
            phys += GB;
        }
    }
}

void mmu_init(void) {
    uart_puts("  Setting up page tables...\n");

    // Zero all tables
    for (int i = 0; i < 512; i++) {
        l0_table[i] = 0;
        l1_table[i] = 0;
        l2_ram_table[i] = 0;
        l2_dev_table[i] = 0;
    }

    // ---- L2 RAM table: map 0x00000000 - 0x3FFFFFFF (1GB) as Normal ----
    // 512 entries × 2MB = 1GB
    for (int i = 0; i < 512; i++) {
        unsigned long phys = (unsigned long)i * (2UL * 1024 * 1024);
        l2_ram_table[i] = phys | BLOCK_NORMAL;
    }

    // The screen. The blocks are bigger than that, but what else is in them also belongs to
    // the graphics processor, and we never use it.
    unsigned long screen;
    unsigned long screen_size = screen_memory(&screen);
    for (unsigned long phys = screen & ~(BLOCK_SIZE - 1); phys < screen + screen_size;
         phys += BLOCK_SIZE)
        l2_ram_table[phys / BLOCK_SIZE] = phys | BLOCK_UNCACHED;

    // ---- L2 Device table: map 0xFC000000 - 0xFFFFFFFF as Device ----
    // This covers all BCM2711 peripherals, ARM local periphs, GIC
    for (unsigned long phys = DEVICES_START; phys < 4 * GB; phys += BLOCK_SIZE)
        l2_dev_table[(phys - 3 * GB) / BLOCK_SIZE] = phys | BLOCK_DEVICE;

    // ---- L1 table: 512 entries, each covers 1GB ----
    // Entry 0: points to l2_ram_table  (covers 0x00000000 - 0x3FFFFFFF)
    // Entry 3: points to l2_dev_table  (covers 0xC0000000 - 0xFFFFFFFF)
    // Others: RAM above the first GB, if there is any
    l1_table[0] = (unsigned long)l2_ram_table | TABLE_ENTRY;
    l1_table[3] = (unsigned long)l2_dev_table | TABLE_ENTRY;
    const memory_range_t *ram;
    for (int i = 0; (ram = memory_get_range(i)); i++)
        map_high_ram(ram->start, ram->end);

    // ---- L0 table: 512 entries, each covers 512GB ----
    // Entry 0: points to l1_table (covers 0x00000000 - 0x7FFFFFFFFF)
    l0_table[0] = (unsigned long)l1_table | TABLE_ENTRY;

    uart_puts("  L0 table at ");
    uart_put_hex((unsigned long)l0_table);
    uart_puts("\n");

    // ---- Configure MAIR_EL1 (Memory Attribute Indirection Register) ----
    // Attr0 = 0x00: Device-nGnRnE
    // Attr1 = 0xFF: Normal, Write-Back, Read-Allocate, Write-Allocate (inner+outer)
    // Attr2 = 0x44: Normal, Non-cacheable (inner+outer)
    unsigned long mair = (0x00UL << (MT_DEVICE * 8)) |
                         (0xFFUL << (MT_NORMAL * 8)) |
                         (0x44UL << (MT_UNCACHED * 8));
    asm volatile("msr mair_el1, %0" :: "r"(mair));

    // ---- Configure TCR_EL1 (Translation Control Register) ----
    // T0SZ = 16  → 48-bit VA space (2^48 = 256TB)
    // IRGN0 = 01 → Normal, inner write-back write-allocate cacheable
    // ORGN0 = 01 → Normal, outer write-back write-allocate cacheable
    // SH0 = 11   → Inner shareable
    // TG0 = 00   → 4KB granule
    // T1SZ = 16  → (same for TTBR1, though we don't use it)
    // EPD1 = 1   → Addresses that would use TTBR1 (0xFFFF...) always fault.
    //              Otherwise a program could use whatever is at physical
    //              address 0 as if it were a page table.
    // IPS = 010  → 40-bit physical address space (1TB)
    unsigned long tcr = (16UL << 0)   |  // T0SZ = 16
                        (1UL  << 8)   |  // IRGN0 = write-back
                        (1UL  << 10)  |  // ORGN0 = write-back
                        (3UL  << 12)  |  // SH0 = inner shareable
                        (0UL  << 14)  |  // TG0 = 4KB
                        (16UL << 16)  |  // T1SZ = 16
                        (1UL  << 23)  |  // EPD1 = no TTBR1 lookups
                        (2UL  << 32);    // IPS = 40-bit PA
    asm volatile("msr tcr_el1, %0" :: "r"(tcr));

    // ---- Set TTBR0_EL1 to our L0 table ----
    asm volatile("msr ttbr0_el1, %0" :: "r"((unsigned long)l0_table));
    // Clear TTBR1 (not used)
    asm volatile("msr ttbr1_el1, %0" :: "r"(0UL));

    // Ensure all table writes are visible before enabling MMU
    asm volatile("dsb ish");

    // Real hardware can hold stale entries from before we started
    asm volatile("tlbi vmalle1");
    asm volatile("ic iallu");
    asm volatile("dsb nsh");
    asm volatile("isb");

    uart_puts("  Enabling MMU...\n");

    // ---- Enable MMU via SCTLR_EL1 ----
    // Bit 0: M   = MMU enable
    // Bit 2: C   = Data cache enable
    // Bit 12: I  = Instruction cache enable
    // Bit 26: nTLSMD = no trap on load/store multiple to device (set to 1)
    // Leave other bits at their reset values
    unsigned long sctlr;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr |= (1UL << 0);     // M = MMU on
    sctlr |= (1UL << 2);     // C = data cache on
    sctlr |= (1UL << 12);    // I = instruction cache on
    asm volatile("msr sctlr_el1, %0" :: "r"(sctlr));

    // Barrier to ensure MMU is fully active
    asm volatile("isb");

    mmu_enabled = 1;
    uart_puts("  MMU enabled! Identity-mapped with caches on.\n");
}

unsigned long *mmu_kernel_l0(void) {
    return l0_table;
}

int mmu_is_enabled(void) {
    return mmu_enabled;
}

void cache_clean_range(const volatile void *addr, unsigned long size) {
    unsigned long ctr;
    asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
    unsigned long line = 4UL << ((ctr >> 16) & 0xF);    // smallest D-cache line

    unsigned long p = (unsigned long)addr & ~(line - 1);
    unsigned long end = (unsigned long)addr + size;
    for (; p < end; p += line)
        asm volatile("dc civac, %0" :: "r"(p) : "memory");
    asm volatile("dsb sy" ::: "memory");
}

void mmu_dump_config(void) {
    unsigned long sctlr, tcr, mair, ttbr0;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    asm volatile("mrs %0, tcr_el1"   : "=r"(tcr));
    asm volatile("mrs %0, mair_el1"  : "=r"(mair));
    asm volatile("mrs %0, ttbr0_el1" : "=r"(ttbr0));

    uart_puts("MMU Configuration:\n");
    uart_puts("  SCTLR_EL1: ");
    uart_put_hex(sctlr);
    uart_puts("\n");
    uart_puts("    MMU:    ");
    uart_puts((sctlr & 1) ? "ON" : "OFF");
    uart_puts("\n    D-Cache: ");
    uart_puts((sctlr & (1 << 2)) ? "ON" : "OFF");
    uart_puts("\n    I-Cache: ");
    uart_puts((sctlr & (1 << 12)) ? "ON" : "OFF");
    uart_puts("\n");

    uart_puts("  TCR_EL1:   ");
    uart_put_hex(tcr);
    uart_puts("\n");
    uart_puts("    T0SZ:   ");
    uart_put_dec(tcr & 0x3F);
    uart_puts(" (");
    uart_put_dec(64 - (tcr & 0x3F));
    uart_puts("-bit VA)\n");

    unsigned long ips = (tcr >> 32) & 0x7;
    static const char *ips_names[] = {
        "32-bit (4GB)", "36-bit (64GB)", "40-bit (1TB)",
        "42-bit (4TB)", "44-bit (16TB)", "48-bit (256TB)"
    };
    uart_puts("    IPS:    ");
    if (ips < 6) uart_puts(ips_names[ips]);
    else uart_put_dec(ips);
    uart_puts("\n");

    uart_puts("  MAIR_EL1:  ");
    uart_put_hex(mair);
    uart_puts("\n");
    uart_puts("    Attr0:  0x");
    uart_put_hex(mair & 0xFF);
    uart_puts(" (Device)\n");
    uart_puts("    Attr1:  0x");
    uart_put_hex((mair >> 8) & 0xFF);
    uart_puts(" (Normal)\n");
    uart_puts("    Attr2:  0x");
    uart_put_hex((mair >> 16) & 0xFF);
    uart_puts(" (Normal, not cacheable)\n");

    uart_puts("  TTBR0_EL1: ");
    uart_put_hex(ttbr0);
    uart_puts("\n");

    // Show mapping summary
    uart_puts("\nMemory map:\n");
    uart_puts("  0x00000000-0x3FFFFFFF  RAM    (Normal, cacheable)\n");
    unsigned long screen;
    unsigned long screen_size = screen_memory(&screen);
    if (screen_size) {
        uart_puts("  ");
        uart_put_hex(screen);
        uart_puts("-");
        uart_put_hex(screen + screen_size - 1);
        uart_puts("  Screen, in there (Normal, not cacheable)\n");
    }
    const memory_range_t *ram;
    for (int i = 1; (ram = memory_get_range(i)); i++) {
        uart_puts("  ");
        uart_put_hex(ram->start);
        uart_puts("-");
        uart_put_hex(ram->end - 1);
        uart_puts("  RAM (Normal, cacheable)\n");
    }
    uart_puts("  0xFC000000-0xFFFFFFFF  Device (UART, GIC, timers)\n");
    uart_puts("  0x8000000000 and up    Private memory, different in each process\n");

    uart_puts("\nPage tables: ");
    uart_put_dec(4 * 4);
    uart_puts(" KB (4 tables x 4KB), plus 24 KB per process\n");
}
