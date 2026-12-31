#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
for arch in i686 x86_64; do
    out="target/story-probe/$arch"
    mkdir -p "$out"
    "${LLVM_MINGW:?Set LLVM_MINGW to the LLVM-MinGW installation}/bin/$arch-w64-mingw32-clang" \
        -std=c11 -Wall -Wextra -Werror -Os -mwindows tests/story-probe/story.c -o "$out/story.exe" -lgdi32 -luser32
done
