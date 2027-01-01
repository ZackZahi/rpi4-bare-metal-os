// mmu.h - Memory Management Unit
//
// AArch64 MMU with 4KB granule, 48-bit VA
// Uses 2MB block mappings (L0 → L1 → L2 block descriptors)
//
// Memory attributes:
//   - Normal (cacheable, write-back) for RAM
//   - Device-nGnRnE for MMIO (UART, GIC, timers, etc.)
//   - Normal, not cacheable, for the screen

#ifndef MMU_H
#define MMU_H

// ---- Page table entry bits ----

#define PT_VALID        (1UL << 0)
#define PT_TABLE        (1UL << 1)    // For L0/L1: points to next-level table
#define PT_BLOCK        (0UL << 1)    // For L1/L2: 1GB/2MB block mapping
#define PT_PAGE         (1UL << 1)    // For L3: 4KB page

// Access flag (must be set or we get access fault)
#define PT_AF           (1UL << 10)

// Shareability
#define PT_ISH          (3UL << 8)    // Inner shareable
#define PT_OSH          (2UL << 8)    // Outer shareable

// Access permissions
#define PT_AP_RW_EL1    (0UL << 6)    // EL1 read/write, EL0 no access
#define PT_AP_RW_ALL    (1UL << 6)    // EL1+EL0 read/write
#define PT_AP_RO_EL1    (2UL << 6)    // EL1 read-only
#define PT_AP_RO_ALL    (3UL << 6)    // EL1+EL0 read-only
#define PT_AP_MASK      (3UL << 6)

// Not global: only valid in the address space (ASID) it was used in
#define PT_NG           (1UL << 11)

// Never execute, in kernel mode (EL1) or user mode (EL0)
#define PT_PXN          (1UL << 53)
#define PT_UXN          (1UL << 54)

// Physical address in an entry
#define PT_ADDR_MASK    0x0000FFFFFFFFF000UL

// Attribute index (selects from MAIR_EL1)
#define PT_ATTR(idx)    ((unsigned long)(idx) << 2)

// Our MAIR indices:
//   0 = Device-nGnRnE (0x00)
//   1 = Normal, cacheable, write-back (0xFF)
//   2 = Normal, not cacheable (0x44): whoever reads the RAM without our cache, such as the
//       graphics processor, sees what we write. Faster than Device.
#define MT_DEVICE       0
#define MT_NORMAL       1
#define MT_UNCACHED     2

// Entry that points to a next-level table
#define TABLE_ENTRY     (PT_VALID | PT_TABLE)

// ---- Functions ----

// Initialize page tables and enable the MMU
// Must be called early, before any cache-sensitive operations
void mmu_init(void);

// The kernel's own top-level page table, which has no private memory (see vm.h)
unsigned long *mmu_kernel_l0(void);

// Query MMU state
int mmu_is_enabled(void);

// Write a memory range back from the D-cache to RAM, so that a core
// running with its MMU and caches off can see it
void cache_clean_range(const volatile void *addr, unsigned long size);

// Print MMU configuration (for the monitor's 'mmu' command)
void mmu_dump_config(void);

#endif // MMU_H
