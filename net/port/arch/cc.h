// cc.h - What lwIP needs to know about the compiler and this kernel
//
// The kernel is built without the C library's headers, so this has to say what is in those.

#ifndef ARCH_CC_H
#define ARCH_CC_H

#define LWIP_NO_STDDEF_H    1
#define LWIP_NO_STDINT_H    1
#define LWIP_NO_INTTYPES_H  1
#define LWIP_NO_LIMITS_H    1
#define LWIP_NO_UNISTD_H    1
#define LWIP_NO_CTYPE_H     1

typedef __SIZE_TYPE__ size_t;
typedef __UINT8_TYPE__ u8_t;
typedef __INT8_TYPE__ s8_t;
typedef __UINT16_TYPE__ u16_t;
typedef __INT16_TYPE__ s16_t;
typedef __UINT32_TYPE__ u32_t;
typedef __INT32_TYPE__ s32_t;
typedef __UINT64_TYPE__ u64_t;
typedef __INT64_TYPE__ s64_t;
typedef __UINTPTR_TYPE__ mem_ptr_t;
typedef __UINTPTR_TYPE__ uintptr_t;
#define NULL ((void *)0)
#define INT_MAX __INT_MAX__
#define SSIZE_MAX __LONG_MAX__
typedef long ssize_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;

#define X8_F  "02x"
#define U16_F "u"
#define S16_F "d"
#define X16_F "x"
#define U32_F "u"
#define S32_F "d"
#define X32_F "x"
#define SZT_F "lu"

// Random numbers, such as for which port to use
unsigned int net_random(void);
#define LWIP_RAND() net_random()
#define LWIP_HOOK_TCP_ISN(ip, port, other_ip, other_port) net_random()

// lwIP has found a mistake in itself or in how we use it. Stops this core with a report.
void net_bug(const char *message) __attribute__((noreturn));
#define LWIP_PLATFORM_ASSERT(message) net_bug(message)
#define LWIP_PLATFORM_DIAG(message)

#endif // ARCH_CC_H
