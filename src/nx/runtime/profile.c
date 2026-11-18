/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/runtime/profile.h"
#ifdef SNX_RUNTIME_PGO_GENERATE
#include <stdio.h>
int __llvm_profile_write_file(void);
#endif
__attribute__((no_profile_instrument_function))
void snx_runtime_profile_write(void) {
#ifdef SNX_RUNTIME_PGO_GENERATE
    if (__llvm_profile_write_file()) fprintf(stderr, "PGO: could not write the runtime profile\n");
#endif
}
