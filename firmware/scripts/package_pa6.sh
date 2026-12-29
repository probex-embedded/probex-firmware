#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
set -euo pipefail
build=$(realpath "$1")
mkdir -p "$2"
out=$(realpath "$2")
kit=$(mktemp -d)
trap 'rm -rf "$kit"' EXIT
src=$(dirname "$0")/../ports/lpc55s69/uf2
name=ProbeX-MCU-Link-PA6
cp "$build"/{pa6-app.uf2,pa6-factory.bin} "$src"/{pa6_uf2.py,README.md} "$kit/"
cd "$kit"
python3 pa6_uf2.py check pa6-app.uf2
test "$(stat -c %s pa6-factory.bin)" = "$((0x90000))"
sha256sum pa6-app.uf2 pa6-factory.bin pa6_uf2.py README.md >SHA256SUMS
zip -q "$name.zip" pa6-app.uf2 pa6-factory.bin pa6_uf2.py README.md SHA256SUMS
cp "$name.zip" "$out/"
cp pa6-app.uf2 "$out/$name.uf2"
cd "$out"
for file in "$name.zip" "$name.uf2"; do
    sha256sum "$file" >"$file.sha256"
done
