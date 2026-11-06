#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copies the runtime built in build-pauth over the Raiders test build's own runtime copy.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
d=$root/local/upstream-validation/recompiled-debug/0400380020056000
cp "$root/build-pauth/scarletnx" "$d/0400380020056000.new" && mv "$d/0400380020056000.new" "$d/0400380020056000"
