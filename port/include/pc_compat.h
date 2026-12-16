/* port/include/pc_compat.h: force-included into every game C file in the PC build (after include/common.h,
   which already maps the N64 "break 0" trap through N64_BREAK()). Neutralises GCC-only spellings so the
   decompiled C compiles with MSVC (C17). Game logic is never changed here; anything that needs real
   behaviour on PC goes in the port/src glue instead. */
#ifndef XG2_PC_COMPAT_H
#define XG2_PC_COMPAT_H

/* the N64 compiler knows sqrtf/fabsf as built-ins, so some game files call them undeclared; MSVC would then
   assume 'int f()' (double argument, result read from eax, the real x87 result left on the FPU stack, which
   fills after 8 calls and turns every later float return into NaN). Declare the C maths library properly.
   tools/find_undeclared_libm.py lists such files. (Before the line below: the C library's own headers need
   their attributes, on Linux) */
#include <math.h>

#define __attribute__(x)
#define __inline__ __inline

/* all game code in one section, bounded by port/src/gamecode.c: the scheduler only preempts a thread that is
   inside game code (port/src/ultra.cpp TryPreempt) */
#ifdef _WIN32
#pragma code_seg(".text$xg2")
#elif defined(__APPLE__)
#pragma clang section text = "__TEXT,__xg2_text,regular,pure_instructions"
#else
#pragma clang section text = "xg2_text"
#endif

#endif
