/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* Pointer authentication disabled at EL1: signing/authentication leave registers alone, while
   combined branch/return instructions must still transfer control to the selected register. */
#include "llvm_steps.h"
#include "common/utilities/endian.h"
#include "common/cpu/aarch64/a64_decoder.h"
#include <stdio.h>
#include <string.h>
#define snx_pauth_qarma5_c test_qarma5
#define snx_pacga_c test_pacga
#include "common/cpu/aarch64/helpers/pauth.c"
#undef snx_pauth_qarma5_c
#undef snx_pacga_c
int main(void) {
    /* QARMA paper, Appendix A, sigma2 S-box, five rounds. These are public cipher test values. */
    if (test_qarma5(0xfb623599da6e8127ull, 0x477d469dec0b8762ull,
                   0x84be85ce9804e94bull, 0xec2802d4e0a488e9ull) != 0xc003b93999b33765ull) return 1;
    const u32 words[] = {0xd503233f, 0xd503237f, 0xd50323bf, 0xd50323ff,
                         0xd65f0bff, 0xd65f0fff, 0xd61f087f, 0xd71f0822};
    unsigned failed = 0;
    for (int jit = 0; jit < 2; ++jit) {
        LlvmSteps steps;
        char error[1024];
        if (llvm_steps_begin(&steps, jit, LLVM_STEPS_HOST, error, sizeof error)) return snx_error("%s", error);
        for (unsigned i = 0; i < sizeof words / sizeof *words; ++i)
            llvm_steps_add(&steps, words[i], 0x1000, SNX_A64_TARGET_SWITCH2);
        if (llvm_steps_load(&steps, error, sizeof error)) return snx_error("%s", error);
        for (unsigned i = 0; i < sizeof words / sizeof *words; ++i) {
            CPU before = {0}, after;
            for (unsigned r = 0; r < 31; ++r) before.x[r] = 0x8000000 + r * 16;
            before.x[31] = 0x1300100000ull;
            before.pc = 0x1000;
            after = before;
            u64 target = steps.steps[i](&after);
            u64 expected = i < 4 ? 0x1004 : i < 6 ? before.x[30] : i == 6 ? before.x[3] : before.x[1];
            if (target != expected || memcmp(before.x, after.x, sizeof before.x) || before.x[31] != after.x[31]) {
                fprintf(stderr, "PAuth %08x JIT %d: target %llx expected %llx\n", words[i], jit,
                        (unsigned long long)target, (unsigned long long)expected);
                failed = 1;
            }
        }
        llvm_steps_end(&steps);
        /* PACGA always computes its code, independently of disabled address authentication. */
        const u32 generic[] = {0x9ac23020, 0x9adf3020, 0x9ac233e1};
        if (llvm_steps_begin(&steps, jit, LLVM_STEPS_HOST, error, sizeof error)) return snx_error("%s", error);
        for (unsigned i = 0; i < 3; ++i) llvm_steps_add(&steps, generic[i], 0x1000, SNX_A64_TARGET_SWITCH2);
        if (llvm_steps_load(&steps, error, sizeof error)) return snx_error("%s", error);
        u64 random = 0x1273ab5490fedcabull;
        for (unsigned i = 0; i < 3; ++i) for (unsigned sample = 0; sample < 128; ++sample) {
            CPU cpu = {0};
            random ^= random << 13; random ^= random >> 7; random ^= random << 17;
            cpu.x[1] = random; cpu.x[2] = random ^ 0xdeadbeef98765432ull; cpu.x[31] = ~random;
            u64 expected = test_pacga(i == 2 ? 0 : cpu.x[1], i == 1 ? cpu.x[31] : cpu.x[2]);
            if (steps.steps[i](&cpu) != 0x1004 || cpu.x[i == 2 ? 1 : 0] != expected || (expected & 0xffffffff)) {
                fprintf(stderr, "PACGA JIT %d instruction %u sample %u failed\n", jit, i, sample);
                failed = 1;
            }
        }
        llvm_steps_end(&steps);
        /* Stripping is not a NOP: exercise dirty upper bits, both canonical ranges, and clean pointers. */
        const u32 strips[] = {0xdac143e0, 0xdac147e0, 0xd50320ff};
        const u64 pointers[] = {0, 0x8000584, 0x7fffffffffull, 0xaa00128008000584ull,
                                0x0080000008000584ull, 0xffffffffffffffffull};
        if (llvm_steps_begin(&steps, jit, LLVM_STEPS_HOST, error, sizeof error)) return snx_error("%s", error);
        for (unsigned i = 0; i < 3; ++i) llvm_steps_add(&steps, strips[i], 0x1000, SNX_A64_TARGET_SWITCH2);
        if (llvm_steps_load(&steps, error, sizeof error)) return snx_error("%s", error);
        for (unsigned i = 0; i < 3; ++i) for (unsigned j = 0; j < sizeof pointers / sizeof *pointers; ++j) {
            CPU cpu = {0};
            unsigned reg = i == 2 ? 30 : 0;
            cpu.x[reg] = pointers[j];
            u64 expected = pointers[j] & 0x7fffffffffull;
            if (pointers[j] & (1ull << 55)) expected |= 0xffffff8000000000ull;
            if (steps.steps[i](&cpu) != 0x1004 || cpu.x[reg] != expected) {
                fprintf(stderr, "XPAC JIT %d instruction %u input %u failed\n", jit, i, j);
                failed = 1;
            }
        }
        llvm_steps_end(&steps);
        /* The whole-function emitter uses a different return path from the individual steps. */
        for (unsigned key = 0; key < 2; ++key) {
            unsigned char image[12];
            snx_st_le32(image, key ? 0xd503237f : 0xd503233f);
            snx_st_le32(image + 4, 0xd2800540); /* mov x0, #42 */
            snx_st_le32(image + 8, key ? 0xd65f0fff : 0xd65f0bff);
            unsigned char leaders[] = {1};
            SnxCodeImage module = {0};
            module.image = image; module.image_size = sizeof image;
            module.base = 0x1000; module.text_size = sizeof image;
            SnxFunction function = {0};
            function.start = 0x1000; function.end = 0x100c; function.count = 3;
            function.leaders = leaders; function.leader_count = 1;
            SnxCodegen codegen = {0};
            codegen.features = SNX_A64_TARGET_SWITCH2;
            codegen.modules = &module; codegen.module_count = 1;
            codegen.functions = &function; codegen.function_count = 1;
            if (llvm_steps_begin(&steps, jit, LLVM_STEPS_HOST, error, sizeof error)) return snx_error("%s", error);
            llvm_steps_add_function(&steps, &codegen, &function);
            if (llvm_steps_load(&steps, error, sizeof error)) return snx_error("%s", error);
            CPU cpu = {0};
            cpu.pc = 0x1000; cpu.x[30] = 0x8000584; cpu.x[31] = 0x1300100000ull;
            GuestFn fn;
            memcpy(&fn, &steps.steps[0], sizeof fn);
            fn(&cpu, 0x1000);
            if (cpu.x[0] != 42 || cpu.pc != 0x8000584 || cpu.x[30] != 0x8000584 || cpu.x[31] != 0x1300100000ull) {
                fprintf(stderr, "PAuth whole function JIT %d key %u failed\n", jit, key);
                failed = 1;
            }
            llvm_steps_end(&steps);
        }
    }
    return failed;
}
