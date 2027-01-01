#!/system/bin/sh
# Invoked via run-as in a newly installed, randomly named test package.
set -eu
root=$PWD
native=$1
export UMESHU_GUEST32_MODE=$2 UMESHU_SHARED_DATA_MODE=$3
export USER=shell
export WINEPREFIX="$root/prefix-$2-$3-$4" TMPDIR="$root/cache" HOME="$root/files"
export WINELOADER="$native/libwine_unix.so" WINESERVER="$native/libwineserver.so"
export WINEUNIXLIBDIR="$native" WINE_DLL_DIR="$root/wine/lib/wine" WINE_DATA_DIR="$root/wine/share/wine"
export LD_LIBRARY_PATH="$native:$root/wine/lib" WINEDLLPATH="$root/$4:$WINE_DLL_DIR"
export WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=d" WINEDEBUG=-all
export FEX_TSOENABLED=1 FEX_MULTIBLOCK=1 FEX_HALFBARRIERTSOENABLED=1
export FEX_VECTORTSOENABLED=0 FEX_MEMCPYSETTSOENABLED=0
case "$5" in
    guest_audio_*.exe) export UMESHU_AUDIO_RATE=48000 UMESHU_AUDIO_METRICS=1 UMESHU_AUDIO_METRICS_MUTE=1 ;;
esac
mkdir -p "$HOME" "$TMPDIR"
if [ ! -d "$WINEPREFIX" ]; then
    cp -r "$root/wine/prefix-template" "$WINEPREFIX"
    # The isolated probe runs without the Kotlin/JNI host. Resolve the
    # shared template's user token for this private test account.
    sed -i 's/__UMESHU_WINE_USER__/shell/g' "$WINEPREFIX"/*.reg
    c="$WINEPREFIX/drive_c"
    win="$c/windows"
    mkdir -p "$WINEPREFIX/dosdevices" "$win"/{system32/drivers,syswow64,fonts,temp,globalization/sorting}
    mkdir -p "$c"/{ProgramData,users/Public,users/shell/AppData/Local/Temp}
    ln -s ../drive_c "$WINEPREFIX/dosdevices/c:"
    ln -s / "$WINEPREFIX/dosdevices/z:"
    ln -s "$WINE_DLL_DIR"/aarch64-windows/* "$win/system32/"
    ln -s "$WINE_DLL_DIR"/i386-windows/* "$win/syswow64/"
    ln -s "$WINE_DLL_DIR"/aarch64-windows/explorer.exe "$win/"
    ln -s "$WINE_DLL_DIR"/aarch64-windows/*.sys "$win/system32/drivers/"
    for dst in system32 syswow64; do
        mkdir -p "$win/$dst/winmetadata"
        ln -s "$WINE_DATA_DIR"/nls/*.nls "$win/$dst/"
        ln -s "$WINE_DATA_DIR"/winmd/* "$win/$dst/winmetadata/"
    done
    ln -s "$WINE_DATA_DIR"/nls/sortdefault.nls "$win/globalization/sorting/"
    ln -sf "$root/$4/libwow64fex.dll" "$win/system32/xtajit.dll"
    ln -sf "$root/$4/libarm64ecfex.dll" "$win/system32/xtajit64.dll"
    echo disable >"$WINEPREFIX/.update-timestamp"
fi
export UMESHU_DIAGNOSTIC_SOCKET="$TMPDIR/diag-$$"
"$native/libguestdiag.so" "$UMESHU_DIAGNOSTIC_SOCKET" > "$TMPDIR/events" &
logger=$!
cleanup() {
    "$WINESERVER" -k 2>/dev/null || true
    kill "$logger" 2>/dev/null || true
    rm -f "$UMESHU_DIAGNOSTIC_SOCKET"
}
trap cleanup EXIT
for i in 1 2 3 4 5 6 7 8 9 10; do test -S "$UMESHU_DIAGNOSTIC_SOCKET" && break; sleep .05; done
test -S "$UMESHU_DIAGNOSTIC_SOCKET"
"$WINESERVER" -p2
exe=$root/$5
shift 5
code=0
timeout -k 2 60 "$WINELOADER" "$exe" "$@" || code=$?
"$WINESERVER" -k || true
timeout 8 "$WINESERVER" -w
sleep .05
cat "$TMPDIR/events"
exit "$code"
