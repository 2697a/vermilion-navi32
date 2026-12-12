#!/bin/sh
# SPDX-License-Identifier: MIT
# scaletest.sh: host cross-check of scan_scale.comp against the accel CPU 3:2 kernel -> $VERMILION_OUT/scaletest.
# Same loader/arch conventions as vkbench.sh. First run scripts/build/glslang-local.sh once for the shader compiler.
. "$(dirname "$0")/lib.sh"
VKH=${VULKAN_HEADERS:-$ROOT/deps/Vulkan-Headers/include}
G=${GLSLANG:-$ROOT/deps/glslang/manual/glslangValidator}
if [ ! -x "$G" ]; then echo "missing $G (run scripts/build/glslang-local.sh)" >&2; exit 1; fi
"$G" -V --target-env vulkan1.1 -o "$ROOT/src/metal-plugin/scan_scale.spv" "$ROOT/src/metal-plugin/scan_scale.comp"
xcrun clang -arch x86_64 -mmacosx-version-min=26.0 -O2 -Wall $PFX -I"$VKH" -o "$OUT/scaletest" "$ROOT/tools/scaletest/scaletest.c"
codesign -fs - "$OUT/scaletest" 2>/dev/null
homecheck "$OUT/scaletest"; echo "built $OUT/scaletest and src/metal-plugin/scan_scale.spv"
