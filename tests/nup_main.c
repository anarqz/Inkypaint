/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nx/runtime/driver/nup.h"
int main(int argc, char** argv) { return argc == 3 ? snx_nup_extract(argv[1], argv[2]) : 2; }
