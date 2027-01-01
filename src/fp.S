// fp.S - Save and load the floating point registers
//
// These are v0-v31, with 128 bits each, and two for status and settings. SIMD uses
// the same ones. Kernel code never changes them: the compiler flag
// -mgeneral-regs-only sees to that. So while a program is in a system call or
// interrupted, its values are still there, and only the scheduler has to save them,
// when it switches to another task.
//
// x0 = an fp_state_t (task.h)

.section ".text"

// void fp_save(fp_state_t *state)
.global fp_save
fp_save:
    stp     q0,  q1,  [x0, #(0*16)]
    stp     q2,  q3,  [x0, #(2*16)]
    stp     q4,  q5,  [x0, #(4*16)]
    stp     q6,  q7,  [x0, #(6*16)]
    stp     q8,  q9,  [x0, #(8*16)]
    stp     q10, q11, [x0, #(10*16)]
    stp     q12, q13, [x0, #(12*16)]
    stp     q14, q15, [x0, #(14*16)]
    stp     q16, q17, [x0, #(16*16)]
    stp     q18, q19, [x0, #(18*16)]
    stp     q20, q21, [x0, #(20*16)]
    stp     q22, q23, [x0, #(22*16)]
    stp     q24, q25, [x0, #(24*16)]
    stp     q26, q27, [x0, #(26*16)]
    stp     q28, q29, [x0, #(28*16)]
    stp     q30, q31, [x0, #(30*16)]
    mrs     x1, fpsr
    mrs     x2, fpcr
    str     x1, [x0, #(32*16)]
    str     x2, [x0, #(32*16 + 8)]
    ret

// void fp_load(const fp_state_t *state)
.global fp_load
fp_load:
    ldp     q0,  q1,  [x0, #(0*16)]
    ldp     q2,  q3,  [x0, #(2*16)]
    ldp     q4,  q5,  [x0, #(4*16)]
    ldp     q6,  q7,  [x0, #(6*16)]
    ldp     q8,  q9,  [x0, #(8*16)]
    ldp     q10, q11, [x0, #(10*16)]
    ldp     q12, q13, [x0, #(12*16)]
    ldp     q14, q15, [x0, #(14*16)]
    ldp     q16, q17, [x0, #(16*16)]
    ldp     q18, q19, [x0, #(18*16)]
    ldp     q20, q21, [x0, #(20*16)]
    ldp     q22, q23, [x0, #(22*16)]
    ldp     q24, q25, [x0, #(24*16)]
    ldp     q26, q27, [x0, #(26*16)]
    ldp     q28, q29, [x0, #(28*16)]
    ldp     q30, q31, [x0, #(30*16)]
    ldr     x1, [x0, #(32*16)]
    ldr     x2, [x0, #(32*16 + 8)]
    msr     fpsr, x1
    msr     fpcr, x2
    ret

// void fp_clear(fp_state_t *state)
.global fp_clear
fp_clear:
    add     x1, x0, #(33*16)
1:  stp     xzr, xzr, [x0], #16
    cmp     x0, x1
    b.lo    1b
    ret
