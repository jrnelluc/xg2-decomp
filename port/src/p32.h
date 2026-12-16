/* port/src/p32.h: P32 for the port's own code that shares game structures or reads the game's globals (the
 * game's own definition is in include/common.h): a pointer the game keeps in memory is 4 bytes, also in the
 * 64-bit build. docs/PORT_64BIT.md */
#pragma once
#include <stdint.h>

/* On x86-64 the game's image and lowmem.cpp's arenas sit below 4 GB, so a 4-byte pointer holds the low 32 bits of
 * the host address directly. On AArch64 (macOS: a 4 GB __PAGEZERO and an ASLR-slid image above 4 GB) a 4-byte
 * pointer in [0x80000000, 0xFFFFFFFF] is the offset from g_xg2_ptr_base (imgBase - 0x90000000, port/src/lowmem.cpp);
 * smaller values (NULL, small integer OSMesg values, PC_LNUM numbers) stay as they are. */
#ifdef __aarch64__
#ifdef __cplusplus
extern "C" uintptr_t g_xg2_ptr_base;
#else
extern uintptr_t g_xg2_ptr_base;
#endif
static inline uint32_t xg2_p32_encode(const void* p) {
    uintptr_t u = (uintptr_t)p;
    uintptr_t lo = g_xg2_ptr_base + (uintptr_t)0x80000000ULL;
    return (u - lo < (uintptr_t)0x80000000ULL) ? (uint32_t)(u - g_xg2_ptr_base) : (uint32_t)u;
}
static inline void* xg2_p32_decode(uint32_t w) {
    return (w >= 0x80000000u) ? (void*)(g_xg2_ptr_base + (uintptr_t)w) : (void*)(uintptr_t)w;
}
#else
static inline uint32_t xg2_p32_encode(const void* p) { return (uint32_t)(uintptr_t)p; }
static inline void* xg2_p32_decode(uint32_t w) { return (void*)(uintptr_t)w; }
#endif

#ifndef P32
#if defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__)
#define P32 __ptr32 __uptr
#else
#define P32
#endif
#endif
/* PC_FN(f): call through a 4-byte function pointer (see include/common.h); C only (__typeof__) */
#ifndef PC_FN
#if (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__)) && !defined(__cplusplus) && defined(__clang__)
#define PC_FN(f) ((__typeof_unqual__(*(f)) *)(f))
#elif (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__)) && !defined(__cplusplus)
#define PC_FN(f) ((__typeof__(*(f)) *)(f))
#else
#define PC_FN(f) (f)
#endif
#endif
