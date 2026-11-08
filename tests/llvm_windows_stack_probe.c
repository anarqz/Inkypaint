/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the inkypaint contributors */
/* A generated function with a frame of more than a page, built for Windows x86-64, must probe its stack: Windows
   commits a thread's stack one guard page at a time, so a frame that jumps past the guard page faults with an access
   violation, and the runtime has no stack left to report it on (the Splatoon 3 crash with a 384 KB frame at
   0x9f057b4 of its code module). The prologue calls ___chkstk_ms, the runtime library of the module defines it, and
   the module links without any compiler runtime */
#include "common/cpu/recompiler/llvm/ir.h"
#include "common/cpu/recompiler/llvm/link.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXIT_SKIPPED 77

static int contains(const unsigned char* data, size_t size, const char* text) {
    size_t n = strlen(text);
    for (size_t i = 0; i + n <= size; i++)
        if (!memcmp(data + i, text, n)) return 1;
    return 0;
}

int main(void) {
    static const char triple[] = "x86_64-w64-windows-gnu";
    char error[512];
    if (snx_ir_init(error, sizeof error)) {
        fprintf(stderr, "FAIL: %s\n", error);
        return 1;
    }
    SnxIr* ir = snx_ir_new_target("probe", '1', triple, error, sizeof error);
    if (!ir) {
        fprintf(stderr, "skipped: %s\n", error);
        return EXIT_SKIPPED;
    }
    /* a function with a 384 KB stack array that it writes, as the Splatoon 3 one has frame to spare */
    LLVMValueRef fn = snx_ir_guest_function(ir, 0x1000);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ir->ctx, fn, "entry");
    LLVMBuilderRef b = LLVMCreateBuilderInContext(ir->ctx);
    LLVMPositionBuilderAtEnd(b, entry);
    LLVMTypeRef frame = LLVMArrayType(ir->t_i8, 393216);
    LLVMValueRef slot = LLVMBuildAlloca(b, frame, "frame");
    LLVMValueRef zero = LLVMConstInt(ir->t_i32, 0, 0);
    LLVMValueRef idx[2] = {zero, LLVMConstInt(ir->t_i32, 100, 0)};
    LLVMValueRef at = LLVMBuildGEP2(b, frame, slot, idx, 2, "at");
    LLVMValueRef store = LLVMBuildStore(b, LLVMConstInt(ir->t_i8, 1, 0), at);
    LLVMSetVolatile(store, 1);
    /* an empty asm that takes the address makes the array escape, so the optimizer keeps the whole frame */
    LLVMTypeRef ptr = LLVMTypeOf(slot);
    LLVMTypeRef asm_type = LLVMFunctionType(LLVMVoidTypeInContext(ir->ctx), &ptr, 1, 0);
    LLVMValueRef sink = LLVMGetInlineAsm(asm_type, "", 0, "r,~{memory}", 11, 1, 0, LLVMInlineAsmDialectATT, 0);
    LLVMBuildCall2(b, asm_type, sink, &slot, 1, "");
    LLVMBuildRetVoid(b);
    LLVMDisposeBuilder(b);
    unsigned char *object = NULL, *rtlib = NULL;
    size_t object_size = 0, rtlib_size = 0;
    int rc = 1;
    if (snx_ir_object(ir, '1', &object, &object_size, error, sizeof error)) {
        fprintf(stderr, "FAIL: %s\n", error);
        goto done;
    }
    if (!contains(object, object_size, "___chkstk_ms")) {
        fprintf(stderr, "FAIL: a function with a 384 KB frame does not call ___chkstk_ms: its stack is not probed\n");
        goto done;
    }
    if (snx_ir_rtlib_object_target('1', triple, &rtlib, &rtlib_size, error, sizeof error)) {
        fprintf(stderr, "FAIL: the runtime library: %s\n", error);
        goto done;
    }
    SnxLinkInput inputs[2] = {{object, object_size, "probe"}, {rtlib, rtlib_size, "rtlib"}};
    static const char* const exports[] = {"F_1000"};
    SnxLinkOutput module = {0};
    if (snx_link(inputs, 2, exports, 1, "probe.dll", &module, error, sizeof error)) {
        fprintf(stderr, "FAIL: the module does not link with the runtime library: %s\n", error);
        goto done;
    }
    free(module.data);
    puts("a Windows function with a 384 KB frame probes its stack, and the module links");
    rc = 0;
done:
    free(object);
    free(rtlib);
    snx_ir_free(ir);
    return rc;
}
