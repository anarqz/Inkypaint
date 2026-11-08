/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The part of every game module the backends don't generate per game: the helpers (cpu_helpers.c) and the C library
   functions LLVM lowers memory intrinsics to. The build embeds its LLVM bitcode. ir.c removes the bitcode's CPU
   attributes and compiles it for the module's target CPU, then link_elf.c, link_coff.c or link_macho.c links that
   object into the module. The modules import nothing, so they need no dynamic symbol resolution.
   It has no writable globals (a miss goes to RtAPI.miss), so the runtime JIT loads a copy of its own into the code
   arena (jit_service.c) without anything being kept twice */
#include "common/cpu/aarch64/cpu.h"
#include "common/cpu/aarch64/cpu_helpers.c"

/* No interpreter here: what a module lacks is compiled by the runtime JIT, and every decoded op has an IR emitter */

#include "common/cpu/recompiler/llvm/libc.inc"

#if defined(__x86_64__)
/* The stack probe of a Windows module. Windows commits a thread's stack as the guard page below it is touched, so a
   function with a frame of more than a page must touch every page on the way down, and LLVM's Windows target calls
   ___chkstk_ms (MinGW) or __chkstk (MSVC) in its prologue with the frame's size in rax. A module links no compiler
   runtime, so the module defines them. Both keep every register, and rsp, as they were (libgcc's ___chkstk_ms). A
   frame that skips the guard page (one function of Splatoon 3 has 384 KB of it) faults with an access violation and no
   stack for the crash report. Other targets never call them */
#define SNX_CHKSTK_BODY \
    "pushq %rcx\n\t" \
    "pushq %rax\n\t" \
    "cmpq $0x1000, %rax\n\t" \
    "leaq 24(%rsp), %rcx\n\t" \
    "jb 2f\n\t" \
    "1:\n\t" \
    "subq $0x1000, %rcx\n\t" \
    "orq $0, (%rcx)\n\t" \
    "subq $0x1000, %rax\n\t" \
    "cmpq $0x1000, %rax\n\t" \
    "ja 1b\n\t" \
    "2:\n\t" \
    "subq %rax, %rcx\n\t" \
    "orq $0, (%rcx)\n\t" \
    "popq %rax\n\t" \
    "popq %rcx\n\t" \
    "ret"
void ___chkstk_ms(void);
void __chkstk(void);
__attribute__((naked)) void ___chkstk_ms(void) { __asm__ volatile(SNX_CHKSTK_BODY); }
__attribute__((naked)) void __chkstk(void) { __asm__ volatile(SNX_CHKSTK_BODY); }
#endif

/* GCC calls libm's round and roundf for ties-away rounding (FCVTA*, FRINTA) unless told -fno-trapping-math, and a
   module links no libm. On the bits, with integers: Clang may not turn them back into a libm call */
double round(double x);
float roundf(float x);
double round(double x) {
    union {
        double d;
        u64 u;
    } v;
    v.d = x;
    int e = (int)((v.u >> 52) & 0x7FF) - 1023;
    if (e >= 52) return x; /* whole already, or infinite or NaN */
    if (e < 0) {           /* under 1: 0 below a half, else 1, with the sign */
        v.u = (v.u & ((u64)1 << 63)) | (e == -1 ? (u64)0x3FF << 52 : 0);
        return v.d;
    }
    v.u += (u64)1 << (51 - e);          /* a half at this exponent, carrying into it */
    v.u &= ~(((u64)1 << (52 - e)) - 1); /* the fraction dropped */
    return v.d;
}
float roundf(float x) {
    union {
        float f;
        u32 u;
    } v;
    v.f = x;
    int e = (int)((v.u >> 23) & 0xFF) - 127;
    if (e >= 23) return x;
    if (e < 0) {
        v.u = (v.u & ((u32)1 << 31)) | (e == -1 ? (u32)0x7F << 23 : 0);
        return v.f;
    }
    v.u += (u32)1 << (22 - e);
    v.u &= ~(((u32)1 << (23 - e)) - 1);
    return v.f;
}
#ifdef _WIN32
/* GNU ld enters a DLL at DllMainCRTStartup, which the C runtime the gcc backend leaves out (-nostdlib) defines: without
   it the DLL would be entered at the start of its code. link_coff.c gives modules no entry */
int DllMainCRTStartup(void* module, unsigned long reason, void* reserved);
int DllMainCRTStartup(void* module, unsigned long reason, void* reserved) {
    (void)module;
    (void)reason;
    (void)reserved;
    return 1;
}
#endif
