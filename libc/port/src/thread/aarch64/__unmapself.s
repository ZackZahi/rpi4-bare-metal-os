// Only for the end of a thread, and there are none
.global __unmapself
.type   __unmapself,%function
__unmapself:
	brk #0
