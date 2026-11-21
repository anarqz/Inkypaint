// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
// UTF-8 paths. Returns 0 on success; otherwise error receives a user-facing message.
int inky_desktop_shortcut(const char* executable, const char* name, const char* title,
                          const char* data, const char* icon, const char* destination,
                          char* error, size_t capacity);
// account is Steam/userdata/<account number>. Steam must be closed before calling.
// artwork contains optional portrait.png, landscape.png, hero.png and logo.png.
int inky_steam_shortcut(const char* executable, const char* name, const char* title,
                        const char* data, const char* icon, const char* account,
                        const char* artwork, char* error, size_t capacity);
int inky_steam_running(void);
#ifdef __cplusplus
}
#endif
