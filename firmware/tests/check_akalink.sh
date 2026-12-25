#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Pass the application build directory and optional previous Lite UF2 images.
set -euo pipefail
cd "$(dirname "$0")/.."
app=${1:-build/unified/app}
if (( $# )); then shift; fi
objdump=$(sed -n 's/^CMAKE_OBJDUMP:FILEPATH=//p' "$app/CMakeCache.txt")
python3 tests/akalink_usb_test.py "$objdump" "$app"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
port=uf2_boot/boards/akalink_lite
capacity=$(sed -n 's/^set(probex_uf2_capacity_akalink_lite \([^)]*\)).*/\1/p' cmake/uf2_layout.cmake)
cat > "$work/board.h" <<'HEADER'
#define BOARD_FLASH_BASE_ADDRESS 0x80000000UL
#define BOARD_NAME "akaLink Lite"
#define BOARD_UF2_SIGNATURE 0x0a4d5048UL
HEADER
cc -std=c11 -Wall -Wextra -Werror -I "$work" -I "$HPM_SDK_BASE/samples/tinyuf2/src" \
   -I "$port" -include "$port/config.h" -DUF2_AKALINK_CAPACITY="$capacity" \
   tests/akalink_uf2_test.c "$port/update.c" -o "$work/uf2"
"$work/uf2" "$app/output/probex.uf2" "$@"
echo '#define BOARD_FLASH_SIZE 0x100000UL' >> "$work/board.h"
cc -std=c11 -I "$work" -I "$HPM_SDK_BASE/samples/tinyuf2/src" \
   tests/akalink_legacy_test.c "$HPM_SDK_BASE/samples/tinyuf2/src/ghostfat.c" -o "$work/legacy"
"$work/legacy" "$app/output/probex.uf2" "$app/output/probex.bin"
