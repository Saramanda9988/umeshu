#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."

out_dir="${OUT_DIR:-$PWD/target/harness/guest-pe}"
if [ -n "${LLVM_MINGW:-}" ]; then
    cc_x86="${CC_X86:-$LLVM_MINGW/bin/i686-w64-mingw32-clang}"
    cc_x64="${CC_X64:-$LLVM_MINGW/bin/x86_64-w64-mingw32-clang}"
else
    cc_x86="${CC_X86:-$(command -v i686-w64-mingw32-clang || command -v i686-w64-mingw32-gcc || true)}"
    cc_x64="${CC_X64:-$(command -v x86_64-w64-mingw32-clang || command -v x86_64-w64-mingw32-gcc || true)}"
fi

if [ -z "$cc_x86" ] || [ ! -x "$cc_x86" ] || [ -z "$cc_x64" ] || [ ! -x "$cc_x64" ]; then
    echo "Set LLVM_MINGW (or CC_X86/CC_X64) to an LLVM-MinGW installation" >&2
    exit 1
fi

make -C tests/guest-probe OUT_DIR="$out_dir" CC_X86="$cc_x86" CC_X64="$cc_x64" verify
