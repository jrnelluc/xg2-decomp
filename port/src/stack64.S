# port/src/stack64.S (Linux and macOS builds; Windows: stack64.asm): run a function on a stack of our own
# (the fixed-address game-thread stacks, port/src/ultra.cpp RunOnFixedStack).
# void xg2_call_on_stack(void *arg, void (*fn)(void *), void *sp): fn never returns.
    .text
#if defined(__aarch64__)
# AAPCS64: arg in x0 (left there for fn), fn in x1, sp in x2.
#ifdef __APPLE__
    .globl _xg2_call_on_stack
    .p2align 2
_xg2_call_on_stack:
#else
    .globl xg2_call_on_stack
    .type xg2_call_on_stack, @function
    .p2align 2
xg2_call_on_stack:
#endif
    and x8, x2, #-16    // 16-byte aligned at the call, as AAPCS64 wants
    mov sp, x8
    mov x29, #0         // (the end of the frame chain for debuggers)
#if defined(__arm64e__)
    blraaz x1
#else
    blr x1
#endif
    brk #1
#ifndef __APPLE__
    .size xg2_call_on_stack, . - xg2_call_on_stack
#endif
#else
# System V: arg in rdi (left there for fn), fn in rsi, sp in rdx.
    .globl xg2_call_on_stack
    .type xg2_call_on_stack, @function
xg2_call_on_stack:
    mov %rdx, %rsp
    and $-16, %rsp      # 16-byte aligned at the call, as the ABI wants
    xor %ebp, %ebp      # (the end of the frame chain for debuggers)
    call *%rsi
    ud2
    .size xg2_call_on_stack, . - xg2_call_on_stack
#endif
#ifdef __APPLE__
    # Reserve [__DATA_end .. mh + 0x22000000+) at execve() time (initprot = PROT_NONE via -Wl,-segprot,__XG2ARENA,---,rw)
    # so libSystem's malloc initialiser cannot take 0xA0000000 (stacks) or 0xB0000000 (frame buffers) before ReserveEarly().
    .zerofill __XG2ARENA,__reserve,_g_xg2_arena_reserve,0x22000000,14
#else
    .section .note.GNU-stack, "", @progbits
#endif
