#!/bin/sh
# Makes the Windows download from yabgu.exe (run sh build.sh first), in the
# "MSYS2 UCRT64" shell:
#   sh package-windows.sh   -> dist/Yabgu/ and dist/yabgu-windows-x86_64.zip
#
# The folder holds yabgu.exe, the GTK DLLs it needs (and the DLLs those need),
# GTK's settings schemas, and the licenses of everything bundled. Nothing has
# to be installed: unzip it anywhere and run yabgu.exe.
set -e
cd "$(dirname "$0")"
prefix=${MINGW_PREFIX:-/ucrt64}          # where MSYS2 keeps GTK
objdump=${OBJDUMP:-objdump}
schemas=${GLIB_COMPILE_SCHEMAS:-glib-compile-schemas}
out=dist/Yabgu

rm -rf "$out" dist/yabgu-windows-x86_64.zip
mkdir -p "$out/share/glib-2.0/schemas" "$out/licenses"
cp yabgu.exe "$out/"
cp LICENSE "$out/LICENSE.txt"

# Copy every DLL yabgu.exe needs from MSYS2, then the ones those need, and so
# on. DLLs that aren't in MSYS2 come with Windows itself.
todo=yabgu.exe
while [ -n "$todo" ]; do
    next=
    for f in $todo; do
        for dll in $($objdump -p "$out/$f" | sed -n 's/^[[:space:]]*DLL Name: //p'); do
            src=$(find "$prefix/bin" -maxdepth 1 -iname "$dll" | head -n 1)
            [ -n "$src" ] || continue
            name=$(basename "$src")
            [ -e "$out/$name" ] && continue
            cp "$src" "$out/"
            next="$next $name"
        done
    done
    todo=$next
done

# GTK reads its settings schemas (the emoji picker in the right-click menu
# needs them). Only GTK's own are bundled.
tmp=$(mktemp -d)
cp "$prefix"/share/glib-2.0/schemas/org.gtk.gtk4.Settings.*.gschema.xml "$tmp/"
$schemas --strict --targetdir="$out/share/glib-2.0/schemas" "$tmp"
rm -rf "$tmp"

# The licenses of the bundled packages (GTK and most of its libraries are
# LGPL), with their exact versions and where their source code is.
packages=$(cd "$out" && for f in *.dll; do pacman -Qqo "$prefix/bin/$f"; done | sort -u)
pacman -Q $packages > "$out/licenses/PACKAGES.txt"
for p in $packages; do
    name=${p#${MINGW_PACKAGE_PREFIX:-mingw-w64-ucrt-x86_64}-}
    if [ -d "$prefix/share/licenses/$name" ]; then
        cp -r "$prefix/share/licenses/$name" "$out/licenses/"
    else
        mkdir -p "$out/licenses/$name"
        case $name in
            gst*) note="GStreamer is under the GNU LGPL, version 2.1 or later (the same text as glib2/COPYING)." ;;
            *)    note="MSYS2 ships no license file for this package; see its page on https://packages.msys2.org" ;;
        esac
        echo "$note" > "$out/licenses/$name/LICENSE.txt"
    fi
done
cat > "$out/licenses/README.txt" <<'EOF'
Yabgu itself is under the MIT license (LICENSE.txt next to yabgu.exe).

To show its window, Yabgu for Windows comes with GTK 4 and the libraries GTK
uses, as built by the MSYS2 project. Their licenses are in this folder, and
PACKAGES.txt lists the exact versions. The source code of every one of them
is at https://packages.msys2.org (search for the package name) and
https://github.com/msys2/MINGW-packages. Most are under the LGPL, so you may
replace any of these DLLs with your own build of the same library.
EOF

(cd dist && zip -qr yabgu-windows-x86_64.zip Yabgu)
echo "Made dist/Yabgu ($(ls "$out" | grep -ci '\.dll$') DLLs) and dist/yabgu-windows-x86_64.zip"
