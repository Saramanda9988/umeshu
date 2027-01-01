#!/bin/sh
# Usage: sh tests/guest-winemetal/run.sh winemetal.so WineUnixDir [legacyWineUnixDir]
# WineUnixDir contains the actual ntdll.so and winemac.so for this build.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd -P)
work=$(mktemp -d "${TMPDIR:-/tmp}/umeshu-winemetal.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
compile_probe() {
    /usr/bin/clang++ -std=c++17 -O2 -I"$root/crates/umeshu-guest/include" -I"$root/upstream/dxmt/src/winemetal" \
        "$root/tests/guest-winemetal/dispatch.mm" -framework Foundation -ldl "$@"
}
compile_probe -o "$work/driver"
compile_probe -DTEST_OWNER -Wl,-export_dynamic -o "$work/window"
unset UMESHU_GUEST32_MODE UMESHU_SHARED_DATA_MODE
"$work/driver" "$2/ntdll.so" "$2/winemac.so" "$1" uninitialized
"$work/window" "$2/ntdll.so" "$2/winemac.so" "$1" window
if [ "$#" = 3 ]; then
    "$work/driver" "$3/ntdll.so" "$3/winemac.so" "$1" legacy
    UMESHU_GUEST32_MODE=window "$work/driver" "$3/ntdll.so" "$3/winemac.so" "$1" reject-window
    UMESHU_SHARED_DATA_MODE=relocated "$work/driver" "$3/ntdll.so" "$3/winemac.so" "$1" reject-relocated
    UMESHU_SHARED_DATA_MODE=unknown "$work/driver" "$3/ntdll.so" "$3/winemac.so" "$1" reject-unknown
fi
