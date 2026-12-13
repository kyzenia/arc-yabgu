#!/bin/sh
# Builds Yabgu's window app. The Argon2 reference code in argon2/ is
# compiled in.
#
#   Linux, with GTK 4:
#     Debian, Ubuntu:   sudo apt install gcc pkg-config libgtk-4-dev
#     Fedora:           sudo dnf install gcc pkgconf gtk4-devel
#     then:             sh build.sh                         -> ./yabgu
#
#   Windows, with Windows' own controls (one yabgu.exe, nothing next to it):
#     in the "MSYS2 UCRT64" shell (https://www.msys2.org):
#       pacman -S mingw-w64-ucrt-x86_64-gcc
#       sh build.sh                                         -> yabgu.exe
#     or on Linux (Debian, Ubuntu: sudo apt install gcc-mingw-w64-x86-64):
#       CC=x86_64-w64-mingw32-gcc sh build.sh               -> yabgu.exe
#
# CC, PKG_CONFIG, GLIB_COMPILE_RESOURCES, WINDRES, OUT and EXTRA (more
# compiler options) can be set if needed.
set -e
cd "$(dirname "$0")"
cc=${CC:-gcc}
argon2="argon2/argon2.c argon2/core.c argon2/ref.c argon2/thread.c argon2/encoding.c argon2/blake2/blake2b.c"
case "${OS:-}:$(uname -s):$cc" in
    Windows_NT:*|*:MINGW*|*:MSYS*|*:UCRT64*|*:CLANG64*|*:CYGWIN*|*mingw32*) windows=1 ;;
    *) windows= ;;
esac
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

if [ -n "$windows" ]; then
    out=${OUT:-yabgu.exe}
    # The icon, the manifest, and the version Windows shows in the file's
    # properties (from YABGU_VERSION in yabgu_core.h).
    version=$(sed -n 's/^#define YABGU_VERSION "\([^"]*\)".*/\1/p' yabgu_core.h)
    numbers=$(echo "$version.0.0.0" | cut -d. -f1-4 | tr . ,)
    case "$cc" in
        *-gcc) windres=${cc%gcc}windres ;;
        *) windres=windres ;;
    esac
    ${WINDRES:-$windres} -DYABGU_RC_VERSION="$numbers" -DYABGU_RC_VERSION_STR="\\\"$version\\\"" \
        yabgu_win.rc -O coff -o "$tmp/resources.o"
    # -mwindows: no console window next to it; -static: no DLLs next to it.
    $cc -O2 -s -Wall -Wextra $EXTRA -municode -mwindows -static -DARGON2_NO_THREADS -I. -Iargon2 \
        -o "$out" yabgu_win.c yabgu_core.c "$tmp/resources.o" $argon2 \
        -lcomctl32 -lcomdlg32 -lshell32 -lshlwapi -ldwmapi -lgdiplus -lgdi32 -luser32 -ladvapi32
else
    out=${OUT:-yabgu}
    pc=${PKG_CONFIG:-pkg-config}
    # The app icon goes inside the program, as a GTK resource.
    ${GLIB_COMPILE_RESOURCES:-glib-compile-resources} --sourcedir=icons --generate-source \
        --target="$tmp/resources.c" icons/yabgu.gresource.xml
    $cc -O2 -s -Wall -Wextra $EXTRA -pthread -DARGON2_NO_THREADS -I. -Iargon2 $($pc --cflags gtk4) \
        -o "$out" yabgu_gui.c yabgu_core.c "$tmp/resources.c" $argon2 $($pc --libs gtk4)
fi
echo "Built $out"
