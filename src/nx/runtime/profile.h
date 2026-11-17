/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_RUNTIME_PROFILE_H
#define SNX_RUNTIME_PROFILE_H
/* Timed exits use _Exit, which bypasses LLVM's atexit profile writer. This is
   empty in normal builds; keeping the call preserves the caller's PGO CFG. */
void snx_runtime_profile_write(void);
#endif
