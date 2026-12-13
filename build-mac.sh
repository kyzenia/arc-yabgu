#!/bin/sh
# Builds Yabgu for macOS: Yabgu.app, a native Mac window around the same
# engine (yabgu_core.c) as the other versions. It runs on macOS 11 (Big Sur)
# and later, on Apple silicon and Intel Macs (one "universal" app).
#
# You need Apple's command line tools (xcode-select --install), nothing else:
#   sh build-mac.sh          -> build/Yabgu.app and dist/yabgu-macos.zip
#   sh build-mac.sh test     -> build/test/Yabgu.app, a build that drives its
#                               own window once and quits (used by the tests
#                               on GitHub; see .github/workflows/macos.yml)
#
# The app is signed "ad hoc" (no Apple developer account), so macOS asks you
# to allow it once: see the README.
#
# CC, ARCHS (default "arm64 x86_64") and EXTRA (more compiler options) can be
# set if needed.
set -e
cd "$(dirname "$0")"

version=$(sed -n 's/^#define YABGU_VERSION "\([^"]*\)".*/\1/p' yabgu_core.h)
[ -n "$version" ] || { echo "Couldn't find YABGU_VERSION in yabgu_core.h" >&2; exit 1; }

if [ "${1:-}" = test ]; then
    app=build/test/Yabgu.app
    flags=-DYABGU_UI_TEST
else
    app=build/Yabgu.app
    flags=
fi
arch_flags=
for a in ${ARCHS:-arm64 x86_64}; do arch_flags="$arch_flags -arch $a"; done

rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"

${CC:-clang} -O2 -Wall -Wextra -fobjc-arc -mmacosx-version-min=11.0 $arch_flags $flags $EXTRA \
    -DARGON2_NO_THREADS -I. -Iargon2 \
    -o "$app/Contents/MacOS/Yabgu" yabgu_mac.m yabgu_core.c \
    argon2/argon2.c argon2/core.c argon2/ref.c argon2/thread.c argon2/encoding.c argon2/blake2/blake2b.c \
    -framework Cocoa
strip -x "$app/Contents/MacOS/Yabgu" 2>/dev/null || true

cp icons/yabgu.icns "$app/Contents/Resources/Yabgu.icns"
cat > "$app/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>     <string>en</string>
    <key>CFBundleExecutable</key>            <string>Yabgu</string>
    <key>CFBundleIconFile</key>              <string>Yabgu</string>
    <key>CFBundleIdentifier</key>            <string>io.github.kyzenia.Yabgu</string>
    <key>CFBundleInfoDictionaryVersion</key> <string>6.0</string>
    <key>CFBundleName</key>                  <string>Yabgu</string>
    <key>CFBundleDisplayName</key>           <string>Yabgu</string>
    <key>CFBundlePackageType</key>           <string>APPL</string>
    <key>CFBundleShortVersionString</key>    <string>$version</string>
    <key>CFBundleVersion</key>               <string>$version</string>
    <key>LSMinimumSystemVersion</key>        <string>11.0</string>
    <key>LSApplicationCategoryType</key>     <string>public.app-category.utilities</string>
    <key>NSHighResolutionCapable</key>       <true/>
    <key>NSSupportsAutomaticTermination</key><false/>
    <key>NSSupportsSuddenTermination</key>   <false/>
    <key>NSHumanReadableCopyright</key>      <string>© 2026 kyzenia. MIT License.</string>
    <!-- "Open With" in the Finder works for any file; .yabgu files get Yabgu's icon. -->
    <key>CFBundleDocumentTypes</key>
    <array>
        <dict>
            <key>CFBundleTypeName</key>          <string>Yabgu encrypted file</string>
            <key>CFBundleTypeRole</key>          <string>Editor</string>
            <key>CFBundleTypeIconFile</key>      <string>Yabgu</string>
            <key>LSHandlerRank</key>             <string>Owner</string>
            <key>LSItemContentTypes</key>        <array><string>io.github.kyzenia.yabgu.file</string></array>
        </dict>
        <dict>
            <key>CFBundleTypeName</key>          <string>Any file</string>
            <key>CFBundleTypeRole</key>          <string>Editor</string>
            <key>LSHandlerRank</key>             <string>Alternate</string>
            <key>LSItemContentTypes</key>        <array><string>public.data</string></array>
        </dict>
    </array>
    <key>UTExportedTypeDeclarations</key>
    <array>
        <dict>
            <key>UTTypeIdentifier</key>          <string>io.github.kyzenia.yabgu.file</string>
            <key>UTTypeDescription</key>         <string>Yabgu encrypted file</string>
            <key>UTTypeIconFile</key>            <string>Yabgu</string>
            <key>UTTypeConformsTo</key>          <array><string>public.data</string></array>
            <key>UTTypeTagSpecification</key>
            <dict><key>public.filename-extension</key><array><string>yabgu</string></array></dict>
        </dict>
    </array>
    <!-- What macOS shows when Yabgu first touches a protected folder. -->
    <key>NSDesktopFolderUsageDescription</key>   <string>Yabgu saves the new file next to the one you chose, then deletes the original.</string>
    <key>NSDocumentsFolderUsageDescription</key> <string>Yabgu saves the new file next to the one you chose, then deletes the original.</string>
    <key>NSDownloadsFolderUsageDescription</key> <string>Yabgu saves the new file next to the one you chose, then deletes the original.</string>
    <key>NSRemovableVolumesUsageDescription</key><string>Yabgu saves the new file next to the one you chose, then deletes the original.</string>
    <key>NSNetworkVolumesUsageDescription</key>  <string>Yabgu saves the new file next to the one you chose, then deletes the original.</string>
</dict>
</plist>
EOF
plutil -lint "$app/Contents/Info.plist" > /dev/null

# "Ad hoc" signature: no developer account needed. Apple silicon Macs only
# run signed programs, and this also seals the app's files.
codesign --force --sign - "$app"
echo "Built $app (version $version)"

if [ -z "$flags" ]; then
    mkdir -p dist
    rm -f dist/yabgu-macos.zip
    ditto -c -k --sequesterRsrc --keepParent "$app" dist/yabgu-macos.zip
    echo "Made dist/yabgu-macos.zip"
fi
