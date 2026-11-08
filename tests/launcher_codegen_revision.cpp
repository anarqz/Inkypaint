// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "../src/common/utilities/codegen_rev.h"
#include <cstdio>

int main() {
    if (snx_codegen_revision("42") != 0 ||
        snx_codegen_revision("42 mods example\nmade opt=2 aot=1 found=1 code=1\n") != 0 ||
        snx_codegen_revision("42\nmade opt=2 aot=1 found=1 code=1\ncodegen 1\n") != 1 ||
        snx_codegen_revision("42\ncodegen 999999999999999999999\n") != 0 ||
        snx_codegen_revision("42\ncodegen 1junk\n") != 0 ||
        !snx_codegen_recompile_reason(0, 1) ||
        snx_codegen_recompile_reason(0, 0) ||
        snx_codegen_recompile_reason(CODEGEN_REV, 1) ||
        snx_codegen_recompile_reason(CODEGEN_REV + 1, 1)) {
        std::fputs("Unexpected codegen stamp or recompile decision\n", stderr);
        return 1;
    }
    return 0;
}
