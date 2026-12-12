#!/bin/bash
# SPDX-License-Identifier: MIT
# glslang-local.sh: cmake-free build of glslangValidator from deps/glslang (glslang 16.0.0, HLSL and SPIRV-Tools off).
# Only for the host-side shader work in tools/scaletest; no system installs.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
GLSL="$ROOT/deps/glslang"
OUT="$GLSL/manual"
INC="$OUT/include"
mkdir -p "$INC/glslang" "$OUT/obj"

# build_info.h from build_info.h.tmpl (@major@/@minor@/@patch@/@flavor@)
sed -e 's/@major@/16/' -e 's/@minor@/0/' -e 's/@patch@/0/' -e 's/@flavor@/Glslang/' \
    "$GLSL/build_info.h.tmpl" > "$INC/glslang/build_info.h"

# glsl_intrinsic_header.h (embeds glslang/ExtensionHeaders/*.glsl)
python3 "$GLSL/gen_extension_headers.py" -i "$GLSL/glslang/ExtensionHeaders" \
    -o "$INC/glslang/glsl_intrinsic_header.h"

SRCS=(
  glslang/GenericCodeGen/CodeGen.cpp glslang/GenericCodeGen/Link.cpp
  glslang/MachineIndependent/glslang_tab.cpp
  glslang/MachineIndependent/attribute.cpp glslang/MachineIndependent/Constant.cpp
  glslang/MachineIndependent/iomapper.cpp glslang/MachineIndependent/InfoSink.cpp
  glslang/MachineIndependent/Initialize.cpp glslang/MachineIndependent/IntermTraverse.cpp
  glslang/MachineIndependent/Intermediate.cpp glslang/MachineIndependent/ParseContextBase.cpp
  glslang/MachineIndependent/ParseHelper.cpp glslang/MachineIndependent/PoolAlloc.cpp
  glslang/MachineIndependent/RemoveTree.cpp glslang/MachineIndependent/Scan.cpp
  glslang/MachineIndependent/ShaderLang.cpp glslang/MachineIndependent/SpirvIntrinsics.cpp
  glslang/MachineIndependent/SymbolTable.cpp glslang/MachineIndependent/Versions.cpp
  glslang/MachineIndependent/intermOut.cpp glslang/MachineIndependent/limits.cpp
  glslang/MachineIndependent/linkValidate.cpp glslang/MachineIndependent/parseConst.cpp
  glslang/MachineIndependent/reflection.cpp
  glslang/MachineIndependent/preprocessor/Pp.cpp glslang/MachineIndependent/preprocessor/PpAtom.cpp
  glslang/MachineIndependent/preprocessor/PpContext.cpp glslang/MachineIndependent/preprocessor/PpScanner.cpp
  glslang/MachineIndependent/preprocessor/PpTokens.cpp
  glslang/MachineIndependent/propagateNoContraction.cpp
  glslang/OSDependent/Unix/ossource.cpp
  glslang/ResourceLimits/ResourceLimits.cpp
  SPIRV/GlslangToSpv.cpp SPIRV/InReadableOrder.cpp SPIRV/Logger.cpp
  SPIRV/SpvBuilder.cpp SPIRV/SpvPostProcess.cpp SPIRV/doc.cpp
  SPIRV/SpvTools.cpp SPIRV/disassemble.cpp
  StandAlone/StandAlone.cpp
)

CXXFLAGS=(-arch x86_64 -mmacosx-version-min=26.0 -std=c++17 -O1 -g0 -DGLSLANG_OSINCLUDE_UNIX -DENABLE_OPT=0 -DENABLE_SPIRV=1
          -I "$GLSL" -I "$INC" -Wno-deprecated-declarations -Wno-unused-but-set-variable)

cd "$GLSL"
OBJS=()
for s in "${SRCS[@]}"; do
  o="$OUT/obj/$(echo "$s" | tr '/' '_' | sed 's/\.cpp$/.o/')"
  OBJS+=("$o")
  if [ ! -e "$o" ] || [ "$s" -nt "$o" ]; then
    echo "cc $s"
    xcrun clang++ "${CXXFLAGS[@]}" -c "$s" -o "$o"
  fi
done
echo "link glslangValidator"
xcrun clang++ -arch x86_64 -mmacosx-version-min=26.0 "${OBJS[@]}" -o "$OUT/glslangValidator"
"$OUT/glslangValidator" --version
