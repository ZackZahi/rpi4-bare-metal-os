// There are no threads, so pthread_create() and fork() fail with this: -ENOSYS
.global __clone
.hidden __clone
.type   __clone,%function
__clone:
	mov x0,#-38
	ret
