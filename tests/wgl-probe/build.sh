#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
for arch in i686 x86_64; do
    out="target/wgl-probe/$arch"
    mkdir -p "$out"
    "${LLVM_MINGW:?Set LLVM_MINGW to the LLVM-MinGW installation}/bin/$arch-w64-mingw32-clang" \
        -Wall -Wextra -Werror -Os tests/wgl-probe/probe.c tests/wgl-probe/compat.c -o "$out/wgl.exe" -lopengl32 -lgdi32 -luser32
done
