#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
bin="${LLVM_MINGW:?Set LLVM_MINGW to the LLVM-MinGW installation}/bin"
for arch in i686 x86_64; do
    out="target/diagnostic-probe/$arch"
    mkdir -p "$out"
    printf 'LIBRARY umeshu_probe_missing.dll\nEXPORTS\nmissing_entry\n' > "$out/missing.def"
    "$bin/$arch-w64-mingw32-dlltool" -d "$out/missing.def" -l "$out/missing.a"
    cc="$bin/$arch-w64-mingw32-clang"
    audio_out="target/diagnostic-probe/audio-$arch"
    mkdir -p "$audio_out"
    "$cc" -Wall -Wextra -Werror -Os tests/diagnostic-probe/audio.c -o "$audio_out/audio.exe" -lwinmm
    "$cc" -Wall -Wextra -Werror -Os tests/diagnostic-probe/probe.c -o "$out/probe.exe"
    "$cc" -Wall -Wextra -Werror -Os -DREQUIRED_IMPORT tests/diagnostic-probe/probe.c \
        "$out/missing.a" -o "$out/missing.exe"
done

# Preserve the missing-DLL fixtures above. Each mismatch has its own game directory.
for arch in i686 x86_64; do
    case "$arch" in
        i686) other=x86_64 ;;
        x86_64) other=i686 ;;
    esac
    out="target/diagnostic-probe/wrong-$arch"
    mkdir -p "$out"
    cp "target/diagnostic-probe/$arch/missing.exe" "$out/missing.exe"
    "$bin/$other-w64-mingw32-clang" -Wall -Wextra -Werror -Os -shared \
        tests/diagnostic-probe/wrong_arch.c -o "$out/umeshu_probe_missing.dll"
done

mkdir -p target/diagnostic-probe/launcher
"$bin/x86_64-w64-mingw32-clang" -Wall -Wextra -Werror -Os tests/diagnostic-probe/launcher.c \
    -o target/diagnostic-probe/launcher/launch64.exe
