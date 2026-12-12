#!/bin/sh
# SPDX-License-Identifier: MIT
# surfprobe.sh: the IOSurface-alias probes -> $VERMILION_OUT/surfprobe (IOSurfaceLookup geometry + Vulkan
# import/pitch/alias, tools/surfprobe/surfprobe.c) and $VERMILION_OUT/surfprobe_metal (the plugin's own multi-plane
# branch, in process, tools/surfprobe/surfprobe_metal.m). x86_64, deployment target 26.0; surfprobe opens RADV
# directly, no loader. Needs VULKAN_HEADERS. Not signed beyond ad hoc, like vkbench.
. "$(dirname "$0")/lib.sh"
VKH=${VULKAN_HEADERS:-$ROOT/deps/Vulkan-Headers/include}
xcrun clang -arch x86_64 -mmacosx-version-min=26.0 -O2 -Wall $PFX -I"$VKH" -o "$OUT/surfprobe" "$ROOT/tools/surfprobe/surfprobe.c" \
  -framework IOSurface -framework CoreFoundation
xcrun clang -arch x86_64 -mmacosx-version-min=26.0 -fobjc-arc -O2 -Wall $PFX -o "$OUT/surfprobe_metal" "$ROOT/tools/surfprobe/surfprobe_metal.m" \
  -framework Foundation -framework Metal -framework IOSurface -framework IOKit
xcrun clang -arch x86_64 -mmacosx-version-min=26.0 -fobjc-arc -O2 -Wall $PFX -o "$OUT/surfprobe_gpuin" "$ROOT/tools/surfprobe/surfprobe_gpuin.m" \
  -framework Foundation -framework Metal -framework IOSurface -framework IOKit
codesign -fs - "$OUT/surfprobe" "$OUT/surfprobe_metal" "$OUT/surfprobe_gpuin" 2>/dev/null
homecheck "$OUT/surfprobe"; homecheck "$OUT/surfprobe_metal"; homecheck "$OUT/surfprobe_gpuin"; echo "built $OUT/surfprobe, $OUT/surfprobe_metal and $OUT/surfprobe_gpuin"
