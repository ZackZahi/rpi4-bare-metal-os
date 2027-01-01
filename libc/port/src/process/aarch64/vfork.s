// A program can't be copied while it runs. posix_spawn(), system() and popen() do work.
.global vfork
.type vfork,%function
vfork:
	mov x0,#-38		// -ENOSYS
	.hidden __syscall_ret
	b __syscall_ret
