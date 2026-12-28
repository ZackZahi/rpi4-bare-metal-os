// vectors.S - Exception vector table for AArch64
//
// The IRQ stub saves ALL registers + ELR_EL1 + SPSR_EL1 onto the
// current task's stack (a "trapframe"), then calls the C handler
// with a pointer to the saved SP. The C handler can modify this
// pointer to switch to a different task's stack. On return, we
// restore from whatever SP the C handler gave us.
//
// A system call or fault in user mode (EL0) saves the same trapframe, but stays
// on the process's kernel stack: SP_EL1, which the CPU switches to by itself.
//
// Trapframe layout (36 x 8 = 288 bytes):
//   sp[0]  = x0
//   sp[1]  = x1
//   ...
//   sp[30] = x30
//   sp[31] = ELR_EL1  (return address)
//   sp[32] = SPSR_EL1 (saved processor state)
//   sp[33] = SP_EL0    (user mode's stack pointer)
//   sp[34] = TPIDR_EL0 (a register that user mode can use freely)
//   sp[35] = padding   (keep 16-byte alignment)

.section ".text.vectors"

.global vectors

// Report an unexpected exception: x0 = vector number (0-15)
.macro FATAL num
    .align 7
    mov     x0, #\num
    b       fatal_entry
.endm

.align 11
vectors:
    // Current EL with SP0
    FATAL 0             // Synchronous
    FATAL 1             // IRQ
    FATAL 2             // FIQ
    FATAL 3             // SError

    // Current EL with SPx  <-- this is us (EL1 using SP_EL1)
    FATAL 4             // Synchronous
    .align 7
    b       irq_entry   // IRQ
    FATAL 6             // FIQ
    FATAL 7             // SError

    // Lower EL using AArch64  <-- user mode
    .align 7
    b       user_entry  // Synchronous: system call or fault
    .align 7
    b       irq_entry   // IRQ
    FATAL 10
    FATAL 11

    // Lower EL using AArch32
    FATAL 12
    FATAL 13
    FATAL 14
    FATAL 15

// ---- Fatal exception entry ----
// Never returns, so registers can be overwritten. Uses a separate
// per-core stack because the current one may be what caused the fault.
fatal_entry:
    mov     x1, sp                  // x1 = SP at the fault
    mov     x2, x30                 // x2 = LR at the fault
    mrs     x3, mpidr_el1
    and     x3, x3, #3
    add     x3, x3, #1
    ldr     x4, =fatal_stacks
    add     x4, x4, x3, lsl #12     // top of this core's 4KB stack
    mov     sp, x4
    bl      fatal_exception_c
hang:
    wfe
    b       hang

// ---- Trapframe save ----
.macro SAVE_REGS
    // Allocate trapframe (36 * 8 = 288 bytes)
    sub     sp, sp, #288

    // Save general-purpose registers
    stp     x0,  x1,  [sp, #(0*8)]
    stp     x2,  x3,  [sp, #(2*8)]
    stp     x4,  x5,  [sp, #(4*8)]
    stp     x6,  x7,  [sp, #(6*8)]
    stp     x8,  x9,  [sp, #(8*8)]
    stp     x10, x11, [sp, #(10*8)]
    stp     x12, x13, [sp, #(12*8)]
    stp     x14, x15, [sp, #(14*8)]
    stp     x16, x17, [sp, #(16*8)]
    stp     x18, x19, [sp, #(18*8)]
    stp     x20, x21, [sp, #(20*8)]
    stp     x22, x23, [sp, #(22*8)]
    stp     x24, x25, [sp, #(24*8)]
    stp     x26, x27, [sp, #(26*8)]
    stp     x28, x29, [sp, #(28*8)]
    str     x30,       [sp, #(30*8)]

    // User mode's registers that the kernel itself doesn't use
    mrs     x0, sp_el0
    mrs     x1, tpidr_el0
    stp     x0, x1, [sp, #(33*8)]
.endm

// Save where the exception came from
.macro SAVE_RETURN_STATE
    mrs     x0, elr_el1
    mrs     x1, spsr_el1
    stp     x0, x1, [sp, #(31*8)]
.endm

// Move to this core's own IRQ stack (uses x1, x2). Once the scheduler lets
// go of a task, another core may resume it and use its stack while we are
// still finishing the C code here.
.macro USE_IRQ_STACK
    mrs     x1, mpidr_el1
    and     x1, x1, #3
    add     x1, x1, #1
    ldr     x2, =irq_stacks
    add     x2, x2, x1, lsl #12     // top of this core's 4KB stack
    mov     sp, x2
.endm

// ---- IRQ entry point ----
irq_entry:
    SAVE_REGS
    SAVE_RETURN_STATE

    // Call C handler: irq_handler_c(sp)
    // x0 = pointer to trapframe (also current SP)
    mov     x0, sp
    USE_IRQ_STACK
    bl      irq_handler_c
    b       resume_task

// ---- System call or fault in user mode ----
// Not on the IRQ stack: a system call can sleep, so what it was doing has to
// stay on the process's own kernel stack.
user_entry:
    SAVE_REGS
    SAVE_RETURN_STATE
    mov     x0, sp
    bl      user_exception_c        // Returns with IRQs off
    mov     x0, sp
    b       resume_task

// ---- void sched_switch(void) ----
// Lets a task leave the CPU without waiting for an interrupt. It saves the
// same trapframe an IRQ would, set up so that resuming the task looks like
// this function returning. The caller holds scheduler_lock with IRQs off;
// sched_switch_c releases the lock once the task is off its stack.
.global sched_switch
sched_switch:
    SAVE_REGS

    // "ELR" = our return address, "SPSR" = EL1h with the current IRQ mask
    mrs     x1, daif
    mov     x2, #5
    orr     x1, x1, x2
    stp     x30, x1, [sp, #(31*8)]

    mov     x0, sp
    USE_IRQ_STACK
    bl      sched_switch_c
    // fall through

// ---- Resume the task whose trapframe is at x0 ----
resume_task:
    // Switch to returned SP (might be a different task)
    mov     sp, x0

    // Restore ELR_EL1 and SPSR_EL1
    ldp     x0, x1, [sp, #(31*8)]
    msr     elr_el1, x0
    msr     spsr_el1, x1
    ldp     x0, x1, [sp, #(33*8)]
    msr     sp_el0, x0
    msr     tpidr_el0, x1

    // Restore general-purpose registers
    ldp     x0,  x1,  [sp, #(0*8)]
    ldp     x2,  x3,  [sp, #(2*8)]
    ldp     x4,  x5,  [sp, #(4*8)]
    ldp     x6,  x7,  [sp, #(6*8)]
    ldp     x8,  x9,  [sp, #(8*8)]
    ldp     x10, x11, [sp, #(10*8)]
    ldp     x12, x13, [sp, #(12*8)]
    ldp     x14, x15, [sp, #(14*8)]
    ldp     x16, x17, [sp, #(16*8)]
    ldp     x18, x19, [sp, #(18*8)]
    ldp     x20, x21, [sp, #(20*8)]
    ldp     x22, x23, [sp, #(22*8)]
    ldp     x24, x25, [sp, #(24*8)]
    ldp     x26, x27, [sp, #(26*8)]
    ldp     x28, x29, [sp, #(28*8)]
    ldr     x30,       [sp, #(30*8)]

    // Deallocate trapframe
    add     sp, sp, #288

    // Return from exception
    eret
