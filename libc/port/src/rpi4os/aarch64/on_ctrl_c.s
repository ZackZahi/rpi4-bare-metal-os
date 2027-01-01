// The kernel makes the program jump here when Ctrl+C is pressed while it calculates (on_ctrl_c in
// syscall.h). It keeps all registers, except for those for floating point.
.global __rpi4os_on_ctrl_c
.hidden __rpi4os_on_ctrl_c
.type __rpi4os_on_ctrl_c,%function
__rpi4os_on_ctrl_c:
	sub sp, sp, #528
	stp q0, q1, [sp, #0]
	stp q2, q3, [sp, #32]
	stp q4, q5, [sp, #64]
	stp q6, q7, [sp, #96]
	stp q8, q9, [sp, #128]
	stp q10, q11, [sp, #160]
	stp q12, q13, [sp, #192]
	stp q14, q15, [sp, #224]
	stp q16, q17, [sp, #256]
	stp q18, q19, [sp, #288]
	stp q20, q21, [sp, #320]
	stp q22, q23, [sp, #352]
	stp q24, q25, [sp, #384]
	stp q26, q27, [sp, #416]
	stp q28, q29, [sp, #448]
	stp q30, q31, [sp, #480]
	mrs x0, fpsr
	mrs x1, fpcr
	str x0, [sp, #512]
	str x1, [sp, #520]
	bl __rpi4os_notice_ctrl_c
	ldr x0, [sp, #512]
	ldr x1, [sp, #520]
	msr fpsr, x0
	msr fpcr, x1
	ldp q0, q1, [sp, #0]
	ldp q2, q3, [sp, #32]
	ldp q4, q5, [sp, #64]
	ldp q6, q7, [sp, #96]
	ldp q8, q9, [sp, #128]
	ldp q10, q11, [sp, #160]
	ldp q12, q13, [sp, #192]
	ldp q14, q15, [sp, #224]
	ldp q16, q17, [sp, #256]
	ldp q18, q19, [sp, #288]
	ldp q20, q21, [sp, #320]
	ldp q22, q23, [sp, #352]
	ldp q24, q25, [sp, #384]
	ldp q26, q27, [sp, #416]
	ldp q28, q29, [sp, #448]
	ldp q30, q31, [sp, #480]
	// The stack pointer stays where it is: the kernel puts that back too
	mov x8, #42	// SYS_RESUME
	svc #0
