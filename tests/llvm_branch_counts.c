/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Run the actual instrumented IR through both native ELF and the JIT, with concurrent callers. */
#include "llvm_steps.h"
#include "common/cpu/recompiler/llvm/ir_int.h"
#include <stdio.h>
#include <threads.h>

static u64 (*g_probe)(CPU*);
static int worker(void* argument) {
    CPU cpu = {0};
    cpu.x[0] = (u64)(uintptr_t)argument;
    for (unsigned i = 0; i < 10000; i++)
        if (g_probe(&cpu) != (cpu.x[0] ? 1 : 0)) return 1;
    return 0;
}
static int run(int jit, char opt, int enabled) {
    LlvmSteps steps;
    char error[1024];
    if (llvm_steps_begin_opt(&steps, jit, 0, opt, error, sizeof error)) return snx_error("%s", error);
    /* Allocate the two entries in the same table that the instruction tests load. */
    llvm_steps_add(&steps, 0xD503201Fu, 0x1000, 0);
    llvm_steps_add(&steps, 0xD503201Fu, 0x2000, 0);
    SnxIr* ir = steps.ir;
    LLVMTypeRef parameter = ir->t_ptr;
    LLVMValueRef probe = LLVMAddFunction(ir->mod, "branch_probe", LLVMFunctionType(ir->t_i64, &parameter, 1, 0));
    snx_ir_begin(ir, probe);
    LLVMBasicBlockRef yes = ir_block(ir, "yes"), no = ir_block(ir, "no");
    LLVMValueRef condition = LLVMBuildICmp(ir->b, LLVMIntNE, ir_x(ir, 0), ir_i64(ir, 0), "");
    LLVMValueRef branch = LLVMBuildCondBr(ir->b, condition, yes, no);
    ir->count_branches = enabled;
    ir_profile_branch(ir, branch, 0x1000, 0xb5000040u);
    LLVMPositionBuilderAtEnd(ir->b, yes);
    LLVMBuildRet(ir->b, ir_i64(ir, 1));
    LLVMPositionBuilderAtEnd(ir->b, no);
    LLVMBuildRet(ir->b, ir_i64(ir, 0));
    LLVMValueRef counts = LLVMGetNamedGlobal(ir->mod, "snx_bp_v1_1000_b5000040");
    if (!!counts != enabled) return snx_error("branch counters must be opt-in");
    LLVMValueRef read = LLVMAddFunction(ir->mod, "branch_read", LLVMFunctionType(ir->t_i64, &parameter, 1, 0));
    snx_ir_begin(ir, read);
    LLVMValueRef value = ir_i64(ir, 0);
    if (counts) {
        LLVMValueRef index[] = {ir_i32(ir, 0), LLVMBuildTrunc(ir->b, ir_x(ir, 0), ir->t_i32, "")};
        LLVMValueRef pointer = LLVMBuildInBoundsGEP2(ir->b, LLVMGlobalGetValueType(counts), counts, index, 2, "");
        value = LLVMBuildLoad2(ir->b, ir->t_i64, pointer, "");
        LLVMSetOrdering(value, LLVMAtomicOrderingMonotonic);
        LLVMSetAlignment(value, 8);
    }
    LLVMBuildRet(ir->b, value);
    steps.fns[0] = probe;
    steps.fns[1] = read;
    if (llvm_steps_load(&steps, error, sizeof error)) return snx_error("%s", error);
    g_probe = steps.steps[0];
    thrd_t a, b, c;
    if (thrd_create(&a, worker, (void*)1) != thrd_success ||
        thrd_create(&b, worker, (void*)1) != thrd_success ||
        thrd_create(&c, worker, NULL) != thrd_success) return snx_error("cannot start branch counter workers");
    int ar, br, cr;
    thrd_join(a, &ar); thrd_join(b, &br); thrd_join(c, &cr);
    CPU cpu = {0};
    u64 taken = steps.steps[1](&cpu);
    cpu.x[0] = 1;
    u64 fall = steps.steps[1](&cpu);
    int failed = ar || br || cr || taken != (enabled ? 20000 : 0) || fall != (enabled ? 10000 : 0);
    if (failed) fprintf(stderr, "O%c jit%d enabled%d: taken=%llu fall=%llu\n", opt, jit, enabled,
                         (unsigned long long)taken, (unsigned long long)fall);
    llvm_steps_end(&steps);
    return failed;
}
int main(void) {
    for (int jit = 0; jit < 2; jit++)
        for (unsigned level = 0; level < 4; level++)
            for (int enabled = 0; enabled < 2; enabled++)
                if (run(jit, (char)('0' + level), enabled)) return 1;
    return 0;
}
