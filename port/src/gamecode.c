/* port/src/gamecode.c: where the game's code lies. The scheduler (ultra.cpp) preempts a thread only while it is
 * inside that range.
 * Windows: all game C is compiled into section ".text$xg2" (port/include/pc_compat.h); the linker orders
 * ".text$xg1" < ".text$xg2" < ".text$xg3", so the two functions here bound it. Their bodies differ on purpose:
 * identical functions would be folded into one by /OPT:ICF.
 * Linux: all game C is compiled into section "xg2_text", and the linker marks its ends (__start_xg2_text,
 * __stop_xg2_text).
 * macOS: all game C is compiled into Mach-O section "__TEXT,__xg2_text", bounded by section$start$ / section$end$. */
#include <stdint.h>

#ifdef _WIN32
#pragma code_seg(".text$xg1")
int xg2_game_code_begin(void) {
    return 0x67616D65;
}
#pragma code_seg(".text$xg3")
int xg2_game_code_end(void) {
    return 0x656E6421;
}
#pragma code_seg()
uintptr_t xg2_game_code_lo(void) {
    return (uintptr_t)&xg2_game_code_begin;
}
uintptr_t xg2_game_code_hi(void) {
    return (uintptr_t)&xg2_game_code_end;
}
#elif defined(__APPLE__)
extern char xg2_text_lo[] __asm("section$start$__TEXT$__xg2_text");
extern char xg2_text_hi[] __asm("section$end$__TEXT$__xg2_text");
uintptr_t xg2_game_code_lo(void) {
    return (uintptr_t)xg2_text_lo;
}
uintptr_t xg2_game_code_hi(void) {
    return (uintptr_t)xg2_text_hi;
}
#else
extern char __start_xg2_text[], __stop_xg2_text[];
uintptr_t xg2_game_code_lo(void) {
    return (uintptr_t)__start_xg2_text;
}
uintptr_t xg2_game_code_hi(void) {
    return (uintptr_t)__stop_xg2_text;
}
#endif
