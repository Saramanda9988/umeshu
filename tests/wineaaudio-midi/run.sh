#!/bin/sh
# Usage: sh tests/wineaaudio-midi/run.sh /path/to/patched/wine-11.0 [real-lib-dir real-bank]
set -eu
src=$(cd "${1:?expected a patched Wine source tree}" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/good" "$tmp/bad" "$tmp/empty"
# Only the unrelated COM/audio types in mmdevapi/unixlib.h need IDL-generated
# headers. Use the real Wine types for every MIDI parameter, header and constant.
printf '%s\n' '#include "wingdi.h"' '#include "mmreg.h"' 'typedef int AUDCLNT_SHAREMODE;' 'typedef INT64 REFERENCE_TIME;' > "$tmp/audioclient.h"
printf '%s\n' 'typedef int EDataFlow;' 'typedef struct key PROPERTYKEY;' 'typedef struct prop PROPVARIANT;' > "$tmp/mmdeviceapi.h"
cc=${CC:-cc}
archflags=; wow_runner=
case $(uname -s) in
  Darwin) shared=-dynamiclib; dl=; ext=dylib
    # arm64 macOS enforces a 4 GiB page-zero segment. Run the WoW64
    # thunk test under x86_64/Rosetta with actual low client addresses.
    archflags="-arch $(uname -m)"; pagezero='-Xarch_x86_64 -Wl,-pagezero_size,0x10000'
    if [ "$(uname -m)" = arm64 ]; then archflags="$archflags -arch x86_64"; fi
    wow_runner='arch -x86_64';;
  Linux) shared=-shared; pagezero=; dl=-ldl; ext=so;;
  *) echo 'Requires macOS or Linux' >&2; exit 1;;
esac
"$cc" $archflags -fPIC "$shared" "$here/fake_synth.c" -o "$tmp/good/libumeshu_midi.$ext"
"$cc" $archflags -fPIC "$shared" -DFAKE_NO_GAIN "$here/fake_synth.c" -o "$tmp/bad/libumeshu_midi.so"
"$cc" $archflags -std=gnu11 -Wall -Werror -Wno-unused-const-variable -Wno-pragma-pack \
    -D__WINESRC__ -DWINE_UNIX_LIB -D_WIN64 -DWINE_NO_DEBUG_MSGS \
    -I"$here" -I"$tmp" -I"$src/include" -I"$src/dlls/wineaaudio.drv" \
    "$here/harness.c" "$src/dlls/wineaaudio.drv/midi.c" -o "$tmp/check" -pthread $pagezero $dl
unset UMESHU_MIDI_NATIVE UMESHU_MIDI_SOUNDFONT FAKE_BAD_ABI FAKE_BAD_RENDER FAKE_BAD_BANK FAKE_UNKNOWN_SYSEX
export WINEUNIXLIBDIR="$tmp/good"
"$tmp/check" absent
export UMESHU_MIDI_SOUNDFONT="$tmp/nonexistent"
"$tmp/check" absent
export UMESHU_MIDI_SOUNDFONT="$tmp/bank.sf2"
: > "$UMESHU_MIDI_SOUNDFONT"
UMESHU_MIDI_NATIVE=0 "$tmp/check" absent
WINEUNIXLIBDIR="$tmp/empty" "$tmp/check" absent
WINEUNIXLIBDIR="$tmp/bad" "$tmp/check" absent
FAKE_BAD_ABI=1 "$tmp/check" absent
"$tmp/check" native "$tmp/good/libumeshu_midi.$ext"
$wow_runner "$tmp/check" wow64 "$tmp/good/libumeshu_midi.$ext"
if [ "$#" -eq 3 ]; then
  WINEUNIXLIBDIR="$2" UMESHU_MIDI_SOUNDFONT="$3" "$tmp/check" real
fi
