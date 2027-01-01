#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${OUT:-$ROOT/target/harness/guest-media}"
WINE_SRC="$ROOT/upstream/wine"
WINE_BUILD="${WINE_BUILD:-}"
NDK_CC="${NDK_CC:-}"
FFMPEG_INC="${FFMPEG_INC:-}"
ANDROID_WINE_BUILD="${ANDROID_WINE_BUILD:-}"
if [[ "${1:-}" == "--wine-build" ]]; then
    WINE_BUILD="${2:?missing directory for --wine-build}"
    shift 2
fi
if [[ $# -gt 0 || -z "$WINE_BUILD" || ! -f "$WINE_BUILD/include/config.h" ]]; then
    echo "Usage: bash tests/guest-media/run.sh --wine-build <configured macOS Wine build>" >&2
    echo "Alternatively set WINE_BUILD. Optional: OUT, LLVM_MINGW, NDK_CC or ANDROID_NDK_HOME, ANDROID_WINE_BUILD, FFMPEG_INC or FFMPEG_PREFIX." >&2
    exit 2
fi
if [[ "$(uname -s)-$(uname -m)" != Darwin-arm64 ]]; then
    echo 'Apple Silicon macOS is required for native audio framework tests.' >&2
    exit 2
fi
WINE_INC_BUILD="$WINE_BUILD/include"
WINE_INC_SRC="$WINE_SRC/include"
TESTS_DIR="$ROOT/tests/guest-media"

if [[ -z "$NDK_CC" && -n "${ANDROID_NDK_HOME:-}" ]]; then
    for dir in "$ANDROID_NDK_HOME"/toolchains/llvm/prebuilt/darwin-*; do
        if [[ -x "$dir/bin/aarch64-linux-android33-clang" ]]; then
            NDK_CC="$dir/bin/aarch64-linux-android33-clang"
            break
        fi
    done
    : "${NDK_CC:?Missing aarch64-linux-android33-clang in ANDROID_NDK_HOME}"
fi
if [[ -n "$NDK_CC" && ! -x "$NDK_CC" ]]; then
    echo "Invalid NDK_CC: $NDK_CC" >&2
    exit 2
fi
if [[ -z "$FFMPEG_INC" && -n "${FFMPEG_PREFIX:-}" ]]; then
    FFMPEG_INC="$FFMPEG_PREFIX/include"
fi
if [[ -n "$FFMPEG_INC" && ! -f "$FFMPEG_INC/libavcodec/avcodec.h" ]]; then
    echo "Invalid FFmpeg headers: $FFMPEG_INC" >&2
    exit 2
fi
if [[ -n "$ANDROID_WINE_BUILD" && ! -f "$ANDROID_WINE_BUILD/include/config.h" ]]; then
    echo "Invalid ANDROID_WINE_BUILD: $ANDROID_WINE_BUILD" >&2
    exit 2
fi
if [[ -n "${LLVM_MINGW:-}" && ! -x "$LLVM_MINGW/bin/i686-w64-mingw32-clang" ]]; then
    echo "Invalid LLVM_MINGW: $LLVM_MINGW" >&2
    exit 2
fi
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
# Keep the native codec test independent of the build's FFmpeg configuration.
printf '%s\n' '#include "config.h"' '#undef HAVE_FFMPEG' > "$OUT/native_media_config.h"

WINE_MACOS_FLAGS=(
    -std=gnu23 -D__WINESRC__ -DWINE_UNIX_LIB
    -Wall -pipe -fcf-protection=none -fvisibility=hidden
    -fno-stack-protector -fno-strict-aliasing
    -Wdeclaration-after-statement -Wempty-body -Wignored-qualifiers
    -Winit-self -Wpointer-arith -Wstrict-prototypes -Wtype-limits
    -Wunused-but-set-parameter -Wvla -Wwrite-strings
    -fPIC -fasynchronous-unwind-tables -Os -DUMESHU_GUEST_EXPERIMENTAL=1
    -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
)

WINE_ANDROID_FLAGS=(
    -D__WINESRC__ -DWINE_UNIX_LIB
    -Wall -pipe -fvisibility=hidden
    -fno-stack-protector -fno-strict-aliasing
    -Wdeclaration-after-statement -Wempty-body -Wignored-qualifiers
    -Winit-self -Wpointer-arith -Wstrict-prototypes -Wtype-limits
    -Wunused-but-set-parameter -Wvla -Wwrite-strings
    -fPIC -fasynchronous-unwind-tables -Os -DUMESHU_GUEST_EXPERIMENTAL=1
    -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
)

echo "=== [1] Cross-target ABI layout verification (ARM64 macOS / PE32 i686 / ARM64 Android) ==="
/usr/bin/clang -std=c11 -Wall -Wextra -Werror -c -I"$WINE_INC_SRC" \
    "$TESTS_DIR/test_abi_layout.c" -o "$OUT/test_abi_layout_macos.o"
if [[ -n "${LLVM_MINGW:-}" && -x "$LLVM_MINGW/bin/i686-w64-mingw32-clang" ]]; then
    "$LLVM_MINGW/bin/i686-w64-mingw32-clang" -std=c11 -Wall -Wextra -Werror -c -I"$WINE_INC_SRC" \
        "$TESTS_DIR/test_abi_layout.c" -o "$OUT/test_abi_layout_pe32.o"
    echo "  PE32 (i686-w64-mingw32-clang): OK"
fi
if [[ -x "$NDK_CC" ]]; then
    "$NDK_CC" -std=c11 -Wall -Wextra -Werror -c -I"$WINE_INC_SRC" \
        "$TESTS_DIR/test_abi_layout.c" -o "$OUT/test_abi_layout_android.o"
    echo "  Android ARM64 (ndk clang): OK"
fi

echo "=== [2] Compile Wine media objects (macOS + Android) ==="
/usr/bin/clang -c -o "$OUT/coreaudio.o" "$WINE_SRC/dlls/winecoreaudio.drv/coreaudio.c" \
    -I"$WINE_SRC/dlls/winecoreaudio.drv" -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" "${WINE_MACOS_FLAGS[@]}"
/usr/bin/clang -c -o "$OUT/coremidi.o" "$WINE_SRC/dlls/winecoreaudio.drv/coremidi.c" \
    -I"$WINE_SRC/dlls/winecoreaudio.drv" -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" "${WINE_MACOS_FLAGS[@]}"
/usr/bin/clang -c -o "$OUT/umeshu_media_unix_macos_native.o" -include "$OUT/native_media_config.h" "$WINE_SRC/dlls/winegstreamer/umeshu_media_unix.c" \
    -DHAVE_UMESHU_MEDIA=1 -I"$WINE_SRC/dlls/winegstreamer" -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" "${WINE_MACOS_FLAGS[@]}"
if [[ -d "$FFMPEG_INC" ]]; then
    /usr/bin/clang -c -o "$OUT/umeshu_media_unix_macos_ffmpeg.o" "$WINE_SRC/dlls/winegstreamer/umeshu_media_unix.c" \
        -DHAVE_UMESHU_MEDIA=1 -DHAVE_FFMPEG=1 -I"$WINE_SRC/dlls/winegstreamer" \
        -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" -I"$FFMPEG_INC" "${WINE_MACOS_FLAGS[@]}"
fi

if [[ -f "$WINE_BUILD/dlls/ntdll/ntdll.so" ]]; then
    /usr/bin/clang -o "$OUT/winecoreaudio.so" -dynamiclib -install_name @rpath/winecoreaudio.so \
        -Wl,-rpath,@loader_path/ "$OUT/coreaudio.o" "$OUT/coremidi.o" "$WINE_BUILD/dlls/ntdll/ntdll.so" \
        -framework CoreFoundation -framework CoreAudio -framework AudioUnit \
        -framework AudioToolbox -framework CoreMIDI
    /usr/bin/clang -o "$OUT/winegstreamer_native.so" -dynamiclib -install_name @rpath/winegstreamer.so \
        -Wl,-rpath,@loader_path/ "$OUT/umeshu_media_unix_macos_native.o" "$WINE_BUILD/dlls/ntdll/ntdll.so"
    echo "  Linked macOS winecoreaudio.so + winegstreamer_native.so against ntdll.so: OK"
fi

if [[ -x "$NDK_CC" && -n "$ANDROID_WINE_BUILD" ]]; then
    "$NDK_CC" -c -o "$OUT/aaudio.o" "$WINE_SRC/dlls/wineaaudio.drv/aaudio.c" \
        -I"$WINE_SRC/dlls/wineaaudio.drv" -I"$ANDROID_WINE_BUILD/include" -I"$WINE_INC_SRC" "${WINE_ANDROID_FLAGS[@]}"
    "$NDK_CC" -c -o "$OUT/midi.o" "$WINE_SRC/dlls/wineaaudio.drv/midi.c" \
        -I"$WINE_SRC/dlls/wineaaudio.drv" -I"$ANDROID_WINE_BUILD/include" -I"$WINE_INC_SRC" "${WINE_ANDROID_FLAGS[@]}"
    "$NDK_CC" -c -o "$OUT/umeshu_media_unix_android_native.o" -include "$OUT/native_media_config.h" "$WINE_SRC/dlls/winegstreamer/umeshu_media_unix.c" \
        -DHAVE_UMESHU_MEDIA=1 -I"$WINE_SRC/dlls/winegstreamer" -I"$ANDROID_WINE_BUILD/include" -I"$WINE_INC_SRC" "${WINE_ANDROID_FLAGS[@]}"
    if [[ -d "$FFMPEG_INC" ]]; then
        "$NDK_CC" -c -o "$OUT/umeshu_media_unix_android_ffmpeg.o" "$WINE_SRC/dlls/winegstreamer/umeshu_media_unix.c" \
            -DHAVE_UMESHU_MEDIA=1 -DHAVE_FFMPEG=1 -I"$WINE_SRC/dlls/winegstreamer" \
            -I"$ANDROID_WINE_BUILD/include" -I"$WINE_INC_SRC" -I"$FFMPEG_INC" "${WINE_ANDROID_FLAGS[@]}"
    fi
    echo "  Compiled Android ARM64 aaudio.o, midi.o, umeshu_media_unix_*.o: OK"
    if [[ -f "$ANDROID_WINE_BUILD/dlls/ntdll/ntdll.so" ]]; then
        "$NDK_CC" -o "$OUT/wineaaudio.so" -shared -Wl,-Bsymbolic -Wl,-soname,wineaaudio.so -Wl,-z,defs \
            "$OUT/aaudio.o" "$OUT/midi.o" "$ANDROID_WINE_BUILD/dlls/ntdll/ntdll.so" -laaudio
        "$NDK_CC" -o "$OUT/winegstreamer_android_native.so" -shared -Wl,-Bsymbolic \
            -Wl,-soname,winegstreamer.so -Wl,-z,defs \
            "$OUT/umeshu_media_unix_android_native.o" "$ANDROID_WINE_BUILD/dlls/ntdll/ntdll.so"
        echo "  Linked Android wineaaudio.so + winegstreamer_android_native.so against ntdll.so (-Wl,-z,defs): OK"
    fi
else
    echo "SKIP Android driver compilation (requires NDK_CC and ANDROID_WINE_BUILD)"
fi

echo "=== [3] Build & run contract + missing-symbol tests ==="
/usr/bin/clang -std=gnu23 -Wall -Wextra -Werror -D__WINESRC__ -DWINE_UNIX_LIB \
    -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" \
    "$TESTS_DIR/test_guest_media_contract.c" -o "$OUT/test_guest_media_contract"
"$OUT/test_guest_media_contract"

/usr/bin/clang -std=gnu23 -Wall -Wextra -Werror -I"$WINE_INC_SRC" \
    "$TESTS_DIR/test_guest_media_missing_sym.c" -o "$OUT/test_guest_media_missing_sym"
"$OUT/test_guest_media_missing_sym"

echo "=== [4] Build & run real winegstreamer WoW64 bridge test ==="
/usr/bin/clang -std=c11 -Wall -Wextra -Werror -dynamiclib -fPIC \
    "$TESTS_DIR/mock_media_lib.c" -o "$OUT/libumeshu_media.dylib"
/usr/bin/clang -std=gnu23 -Wall -Wextra -D__WINESRC__ -DWINE_UNIX_LIB \
    -I"$WINE_SRC/dlls/winegstreamer" -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" \
    "$TESTS_DIR/test_winegstreamer_bridge.c" "$OUT/umeshu_media_unix_macos_native.o" \
    -o "$OUT/test_winegstreamer_bridge" -lpthread
WINEUNIXLIBDIR="$OUT" "$OUT/test_winegstreamer_bridge"

echo "=== [5] Build & run real wineaaudio.drv (aaudio.c + midi.c) WoW64 bridge test ==="
/usr/bin/clang -std=c11 -Wall -Wextra -Werror -dynamiclib -fPIC \
    "$TESTS_DIR/mock_midi_lib.c" -o "$OUT/libumeshu_midi.dylib"
touch "$OUT/dummy.sf2"
/usr/bin/clang -c -o "$OUT/aaudio_host.o" "$WINE_SRC/dlls/wineaaudio.drv/aaudio.c" \
    -I"$TESTS_DIR/stub_include" -I"$WINE_SRC/dlls/wineaaudio.drv" \
    -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" "${WINE_MACOS_FLAGS[@]}"
/usr/bin/clang -c -o "$OUT/midi_host.o" "$WINE_SRC/dlls/wineaaudio.drv/midi.c" \
    -I"$TESTS_DIR/stub_include" -I"$WINE_SRC/dlls/wineaaudio.drv" \
    -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" "${WINE_MACOS_FLAGS[@]}"
/usr/bin/clang -std=gnu23 -Wall -Wextra -D__WINESRC__ -DWINE_UNIX_LIB \
    -I"$TESTS_DIR/stub_include" -I"$WINE_SRC/dlls/wineaaudio.drv" \
    -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" \
    "$TESTS_DIR/test_aaudio_bridge.c" "$OUT/aaudio_host.o" "$OUT/midi_host.o" "$OUT/libumeshu_midi.dylib" \
    -Wl,-rpath,"$OUT" -o "$OUT/test_aaudio_bridge" -lpthread
WINEUNIXLIBDIR="$OUT" UMESHU_MIDI_SOUNDFONT="$OUT/dummy.sf2" "$OUT/test_aaudio_bridge"

echo "=== [6] Build & run real winecoreaudio.drv (coreaudio.c + coremidi.c) WoW64 bridge test ==="
/usr/bin/clang -std=gnu23 -Wall -Wextra -D__WINESRC__ -DWINE_UNIX_LIB \
    -I"$WINE_SRC/dlls/winecoreaudio.drv" -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" \
    "$TESTS_DIR/test_coreaudio_bridge.c" "$OUT/coreaudio.o" "$OUT/coremidi.o" \
    -framework CoreFoundation -framework CoreAudio -framework AudioUnit \
    -framework AudioToolbox -framework CoreMIDI -lpthread \
    -o "$OUT/test_coreaudio_bridge"
"$OUT/test_coreaudio_bridge"

echo "=== [7] Build & run deterministic CoreAudio/CoreMIDI WoW64 runtime + RT bridge test ==="
/usr/bin/clang -std=gnu23 -Wall -Wextra -D__WINESRC__ -DWINE_UNIX_LIB \
    -I"$WINE_SRC/dlls/winecoreaudio.drv" -I"$WINE_INC_BUILD" -I"$WINE_INC_SRC" \
    "$TESTS_DIR/test_coreaudio_mock_bridge.c" "$OUT/coreaudio.o" "$OUT/coremidi.o" \
    -framework CoreFoundation -lpthread \
    -o "$OUT/test_coreaudio_mock_bridge"
"$OUT/test_coreaudio_mock_bridge"

echo "PASS guest media native contract and bridge tests"
