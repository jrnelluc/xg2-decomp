typedef signed char s8; typedef unsigned char u8; typedef signed short s16; typedef unsigned short u16;
typedef signed int s32; typedef unsigned int u32; typedef float f32;
typedef struct { u32 w0, w1; } G;
typedef unsigned long long u64; typedef signed long long s64;
typedef double f64; typedef volatile s32 vs32;
typedef volatile u32 vu32;
/* P32: a pointer the game keeps in memory (struct field, global, array element), 4 bytes as on the N64.
 * `T *P32 name`. Nothing on the N64 and in the 32-bit PC build; in the 64-bit PC build a 32-bit pointer
 * (MSVC/clang __ptr32, widened with zero extension), so the game's data layouts stay the N64's. Everything
 * the game points at lives below 4 GB there. docs/PORT_64BIT.md */
#if defined(TARGET_PC) && (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__))
#define TARGET_PC64 1  /* the 64-bit PC build (for the few spots that need their own code there) */
#define P32 __ptr32 __uptr
#else
#define P32
#endif
/* PC_ADDR(n): a 32-bit number the game turns into an address (a pointer returned or kept as an s32). The game's
 * addresses are "negative" (0x90000000 up on PC, as on the N64), so the 64-bit PC build must widen it with zero
 * extension, not sign extension (on AArch64 port/clang/xg2_ptr32.cpp turns (T *)PC_ADDR(n) back into the 64-bit
 * address above g_xg2_ptr_base). Nothing on the N64. tools/fix_addr.py adds it where tools/warn64.py says */
#if defined(TARGET_PC) && defined(__aarch64__)
extern unsigned long g_xg2_ptr_base;
static inline unsigned long xg2_pc_addr_decode(u32 w) {
    return (w >= 0x80000000u) ? (g_xg2_ptr_base + (unsigned long)w) : (unsigned long)w;
}
#endif
#ifdef TARGET_PC
#define PC_ADDR(n) ((u32)(n))
#else
#define PC_ADDR(n) (n)
#endif
/* PC_N64ADDR(p): an address used as a number, as the N64 has it (80147910 takes an object's address as its
 * animation phase). The PC puts things elsewhere, a different place in each build: this is the N64 address of
 * the same byte (0 for memory outside the N64's RAM). On the N64, the plain cast. tools/addrnum.py finds them */
#ifdef TARGET_PC
unsigned int xg2_pc_to_n64(const void *p);
#define PC_N64ADDR(p) ((s32)xg2_pc_to_n64(p))
#else
#define PC_N64ADDR(p) ((s32)(p))
#endif
/* PC_FN(f): a call through a function pointer the game keeps in memory, PC_FN(o->fn)(args). In the 64-bit PC
 * build the compilers (MSVC, and clang) load 8 bytes when calling straight through a 4-byte (P32) function
 * pointer; converted to a normal function pointer first, the call is right. Nothing on the N64 or in the 32-bit
 * PC build. tools/mark_calls.py adds it to every call through a pointer. Clang (Linux) keeps the 4-byte
 * pointer's address space on the function type itself, so its conversion strips it (__typeof_unqual__, clang 19 on) */
#if defined(TARGET_PC) && (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__)) && defined(__clang__)
#define PC_FN(f) ((__typeof_unqual__(*(f)) *)(f))
#elif defined(TARGET_PC) && (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__))
#define PC_FN(f) ((__typeof__(*(f)) *)(f))
#else
#define PC_FN(f) (f)
#endif
/* PC_LNUM(D_00085388, 0x85388): a linker number (a size the game uses through a symbol's address). The 64-bit
 * build's code reaches symbols relative to itself and can't hold one at a fixed low address: the number is used
 * directly there. Nothing on the N64 or in the 32-bit PC build */
#if defined(TARGET_PC) && (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__))
#define PC_LNUM(sym, n) ((u8 *)(u64)(n))
#else
#define PC_LNUM(sym, n) (sym)
#endif
/* PC_PARAM_AS(T, P, name) / PC_PARAM_BITS(T, P, name): a parameter the function declares as T but every caller
 * passes as P, a type of the same size from the other register class (a float for an s32, or the reverse). On
 * the N64 both travel as the same 32 bits (after a non-float first argument, floats go in integer registers)
 * and the function reads the bits; the 32-bit PC build passes both on the stack, the same. 64-bit conventions
 * pass floats and numbers in different registers: there the parameter is declared as P (name##_pc) and
 * PC_PARAM_BITS, first in the body (no ';'), gives the function its bits as T. tools/abi64_ast.py finds them */
/* The callers of one function don't always agree (one file types the value as a float, another as an s32: the
 * same 32 bits on the N64). The definition takes what most callers pass; a file that passes the other type
 * declares that parameter PC_DECL_AS(T, P) (its own type T, P in the 64-bit build) and passes PC_ARG_AS(T, P, e):
 * the same bits, as a P. tools/fix_classes.py applies all three */
#if defined(TARGET_PC) && (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__))
#define PC_PARAM_AS(T, P, name) P name##_pc
#define PC_PARAM_BITS(T, P, name) T name = ((union { P p; T t; }){name##_pc}).t;
#define PC_DECL_AS(T, P) P
#define PC_ARG_AS(T, P, e) (((union { T t; P p; }){(e)}).p)
#else
#define PC_PARAM_AS(T, P, name) T name
#define PC_PARAM_BITS(T, P, name)
#define PC_DECL_AS(T, P) T
#define PC_ARG_AS(T, P, e) (e)
#endif
/* PC_NUM_AS(T, e): a small number (s8, u8, s16, u16) passed to a function that takes more bytes than this file's
 * declaration of it says: `s32 func_800DD004(s32, s8, s32);` for `s32 func_800DD004(s32 lo, s32 v, s32 hi)`. The
 * N64 passes the value cut to T and widened to the whole register, and the function reads all of it. Windows
 * passes only T's bytes; the function then reads leftovers above them (800DD9C4: -1 from the save became 255). So
 * the PC builds declare the parameter as the function has it, PC_DECL_AS(T, P), and pass PC_NUM_AS(T, e): cut to
 * T as the N64 did, then widened by the declaration. tools/argwidth.py finds such calls and --fix writes both */
#if defined(TARGET_PC) && (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__))
#define PC_NUM_AS(T, e) ((T)(e))
#else
#define PC_NUM_AS(T, e) (e)
#endif
/* PC_N64_ARG(x): an argument the matched call leaves out that the N64 passed all the same (the register still
 * held x, and the callee reads it). Nothing on the N64, so the call stays as matched; the PC builds pass x.
 * tools/abi64_ast.py "count" finds such calls */
#ifdef TARGET_PC
#define PC_N64_ARG(x) x
#else
#define PC_N64_ARG(x)
#endif
/* PC_DEFINED(stmt): gives a value the game leaves undefined, and never uses, a definite one (an output a path
 * doesn't write, then stored: 80063F7C). The N64 kept whatever was there; each PC build would keep its own
 * leftovers, which the replay tests comparing the builds (or runs) would count. Nothing on the N64 */
#ifdef TARGET_PC
#define PC_DEFINED(stmt) stmt
#else
#define PC_DEFINED(stmt)
#endif
/* PC_STDARG: the game's own va_list (80065958, 80066574) walks 4-byte argument slots in memory. 64-bit calling
 * conventions don't lay variadic arguments out like that (Windows: 8-byte slots, register arguments stored only
 * for the real va_start; Linux: registers saved apart from the stack ones), so the 64-bit build uses <stdarg.h>.
 * PC_VA_PTR: an address the caller may have passed as an s32 (upper half undefined): the low 4 bytes, widened
 * with zero extension */
#if defined(TARGET_PC) && (defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__))
#define PC_STDARG 1
#ifdef __aarch64__
static inline void *xg2_va_ptr_decode(u64 raw) {
    unsigned long lo = g_xg2_ptr_base + 0x80000000UL;
    if (raw - lo < 0x80000000UL) return (void *)raw;
    return (void *)xg2_pc_addr_decode((u32)raw);
}
#define PC_VA_PTR(ap, T) ((T)xg2_va_ptr_decode(va_arg(ap, u64)))
#else
#define PC_VA_PTR(ap, T) ((T)(u64)(u32)va_arg(ap, u64))
#endif
#endif
#include "structs.h"
/* zero-size s32 member used only to give a byte struct 4-byte alignment (800D2638); not needed on PC */
#ifdef TARGET_PC
#define N64_ALIGN4_FIELD
#else
#define N64_ALIGN4_FIELD s32 al[0];
#endif
/* debug trap ("break 0" on N64; the PC build defines TARGET_PC via port/include/pc_compat.h) */
#ifdef TARGET_PC
#define N64_BREAK() __debugbreak()
#else
#define N64_BREAK() __asm__ volatile ("break 0")
#endif
/* PC_HOOK(call): a call into the PC port at a point where loaded data needs converting (byte order);
 * nothing at all on the N64, so matched code stays byte-identical. Hooks: port/src/assets.cpp */
#ifdef TARGET_PC
#define PC_HOOK(call) call
void xg2_swap32s(void *p, u32 count);
void xg2_convert_pack(u8 *pack, u32 size);
int xg2_convert_dls(void *file, unsigned size);
void xg2_convert_module(u8 *base, u8 *hdr, u32 size);
s32 xg2_overlay_load(void *dst, u32 size);
s32 xg2_unlzhuf(u32 rom, void *dst, u32 size);
s32 xg2_lzhuf_stream_begin(u32 rom);
s32 xg2_lzhuf_stream_byte(void);
void xg2_convert_asset(u32 id, u8 *data, u32 size);
void xg2_convert_resource(u32 id, u8 *data, u32 size);
void xg2_convert_skinned(u8 *p, u32 size);
void xg2_swap16s(void *p, u32 count);
void xg2_convert_track_blk(u8 *blk, u32 size, u32 mdoff);
void xg2_heap_alloc(u32 addr, u32 bytes);
void xg2_heap_kind(void *p, u32 bytes, int kind);
void xg2_convert_anim_table(u8 *p, u32 size);
void xg2_convert_ghost(u8 *data, u32 size);
#else
#define PC_HOOK(call)
#endif
/* the upper half of a 32-bit value read as 16 bits through a pointer (e.g. LAP(): *(s16 *)&s32): on the
 * big-endian N64 it sits at the lower address, on PC at +2 */
#ifdef TARGET_PC
#define N64_HI16(p) ((s16 *)(p) + 1)
#else
#define N64_HI16(p) ((s16 *)(p))
#endif
/* N64_SUBWORD(o, n): where the n-byte part at N64 (big-endian) byte offset o of an aligned 32-bit word sits
 * on PC (little-endian); N64_LO16_IDX: the index of a word's low half when it is read as s16[2] */
#ifdef TARGET_PC
#define N64_SUBWORD(o, n) (((o) & ~3) + 4 - (n) - ((o) & 3))
#define N64_LO16_IDX 0
#else
#define N64_SUBWORD(o, n) (o)
#define N64_LO16_IDX 1
#endif
/* "a small id or a pointer" told apart by sign: N64 addresses (0x80...) are negative; PC pointers usually
 * are not, so the PC also counts anything from 0x10000 up as a pointer (ids are small: text has 319) */
#ifdef TARGET_PC
#define N64_IS_PTR(v) ((v) < 0 || (u32)(v) >= 0x10000)
#else
#define N64_IS_PTR(v) ((v) < 0)
#endif
/* hardware register read (e.g. AI_LEN 0xA4500004); the PC port answers it in port/src/ultra.cpp */
#ifdef TARGET_PC
u32 xg2_io_read32(u32 addr);
#define N64_IO_READ32(addr) xg2_io_read32(addr)
#else
#define N64_IO_READ32(addr) (*(vu32 *)(addr))
#endif
