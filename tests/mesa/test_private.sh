#!/bin/bash
# SPDX-License-Identifier: MIT
# No GPU, IOKit session, admin privileges, network or source-tree edits.
set -eu
umask 077
cd "$(dirname "$0")"
here="$PWD"
repo=${1:-../..}
repo=$(cd "$repo" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export TMPDIR="$work"
common=src/amd/common/darwin
cd "$work"
count=0
for f in "$repo"/patches/mesa/00{0[1-9],1[0-9],20}-*.patch; do
    git apply --allow-empty --include='include/darwin/navi48_native_abi.h' \
        --include="$common/ac_darwin_kext.c" --include="$common/ac_darwin_kext.h" "$f"
    count=$((count+1))
done
test "$count" -gt 0
printf 'Replayed selected Darwin source hunks from %s Mesa patches\n' "$count"
patch="$repo/patches/mesa/0021-radv-darwin-private-heap.patch"
git apply --whitespace=error --check "$patch"
git apply --whitespace=error "$patch"
git apply --check --reverse "$patch"
patch="$repo/patches/mesa/0023-radv-darwin-ws-texture.patch"
git apply --whitespace=error --check "$patch"
git apply --whitespace=error "$patch"
git apply --check --reverse "$patch"
args=(-Wall -Wextra -Werror -O2 -fvisibility=hidden -I"$here" -I"$common" -Iinclude/darwin)
src="$common/ac_darwin_kext.c"
for test in "$here/test.c" "$here/test_ws.c"; do
    clang -std=c11 "${args[@]}" "$src" "$test" -o runner
    ./runner
    clang -std=c11 "${args[@]}" -O1 -fsanitize=address,undefined -fno-sanitize-recover=all "$src" "$test" -o sanitized
    ./sanitized
done
printf 'PASS AddressSanitizer and UndefinedBehaviorSanitizer\n'
clang -std=c11 "${args[@]}" -c "$src" -o transport.o
clang++ -std=c++17 "${args[@]}" -I"$repo/src/vermilion-boot" -dynamiclib \
    "$here/bridge.cpp" "$here/bridge_ws.cpp" transport.o -o test-bridge.dylib
python3 -IB "$here/dynamic.py" "$work/test-bridge.dylib"
python3 -IB "$here/dynamic_ws.py" "$work/test-bridge.dylib"
