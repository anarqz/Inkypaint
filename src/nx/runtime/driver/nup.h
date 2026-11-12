/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SNX_NUP_H
#define SNX_NUP_H
#ifdef __cplusplus
extern "C" {
#endif
/* Import an unencrypted NUP v1 Raiders base and newest complete update into a new folder.
   The original is read-only. A failed extraction never publishes a partial output. */
int snx_nup_extract(const char* input, const char* output);
#ifdef __cplusplus
}
#endif
#endif
