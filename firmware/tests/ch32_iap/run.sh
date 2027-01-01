#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc -std=c11 -Wall -Wextra -Werror -Itests/ch32_iap -Iports/ch32v30x/iap \
    tests/ch32_iap/replay.c ports/ch32v30x/iap/transfer.c ports/ch32v30x/iap/storage.c -o "$work/replay"
"$work/replay"
PYTHONPATH=scripts python3 tests/ch32_iap/host.py
