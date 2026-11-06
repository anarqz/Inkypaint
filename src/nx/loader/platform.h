/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_NX_PLATFORM_H
#define SNX_NX_PLATFORM_H
#include <stdint.h>
/* Until the extracted metadata exposes the target hardware, Raiders is the
   verified Switch 2 input. Keep every other title on its existing model. */
static inline int snx_nx_is_switch2(uint64_t title_id) {
    return title_id == UINT64_C(0x0400380020056000);
}
static inline unsigned snx_nx_core_count(uint64_t title_id) {
    return snx_nx_is_switch2(title_id) ? 8 : 4;
}
#endif
