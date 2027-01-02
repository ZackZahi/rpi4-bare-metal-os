// string.h - The functions of the C library that lwIP uses. They are in memory.c and net.c.

#ifndef STRING_H
#define STRING_H

void *memcpy(void *to, const void *from, __SIZE_TYPE__ size);
void *memset(void *p, int value, __SIZE_TYPE__ size);
void *memmove(void *to, const void *from, __SIZE_TYPE__ size);
int memcmp(const void *a, const void *b, __SIZE_TYPE__ size);
__SIZE_TYPE__ strlen(const char *text);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, __SIZE_TYPE__ size);

#endif // STRING_H
