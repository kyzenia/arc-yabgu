#!/bin/bash
# Runs Yabgu's own test suite (tests/run_tests.sh at the top of the repo) on
# the engine as the Android app builds it: with the Android NDK, for each
# phone chip, through qemu. No phone needed.
#
#   bash android/tests/run_engine_tests.sh               all chips
#   bash android/tests/run_engine_tests.sh armv7         one chip
#
# Needs Linux, the Android NDK (found through ANDROID_NDK_HOME or ANDROID_HOME),
# qemu-user-static, and what the suite itself needs (Python 3 with argon2-cffi).
HERE="$(cd "$(dirname "$0")" && pwd)"
SUITE="$HERE/../../tests/run_tests.sh"
NDK_VERSION=28.2.13676358     # the one the app's build uses

chips=()
for a in "$@"; do
    case "$a" in
        arm64|armv7|x86_64) chips+=("$a") ;;
        *) echo "Unknown option: $a (use arm64, armv7, x86_64)"; exit 2 ;;
    esac
done
[ ${#chips[@]} = 0 ] && chips=(arm64 armv7 x86_64)

NDK=${ANDROID_NDK_HOME:-${ANDROID_HOME:-$ANDROID_SDK_ROOT}/ndk/$NDK_VERSION}
export NDK_CLANG="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang"
if [ ! -x "$NDK_CLANG" ]; then
    echo "Can't find the Android NDK. Set ANDROID_NDK_HOME, or ANDROID_HOME with NDK $NDK_VERSION installed."
    exit 2
fi

# The suite builds its test program with $CC. This one builds it with the NDK
# and leaves a launcher that runs it through qemu.
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
cat > "$W/cc" <<'EOF'
#!/bin/bash
args=(); out=
while [ $# -gt 0 ]; do
    if [ "$1" = -o ]; then out=$2; shift 2; continue; fi
    args+=("$1"); shift
done
"$NDK_CLANG" --target="$NDK_TARGET" -static "${args[@]}" -o "$out.bin" || exit 1
printf '#!/bin/sh\nexec %s "%s" "$@"\n' "$QEMU" "$(realpath "$out.bin")" > "$out"
chmod +x "$out"
EOF
chmod +x "$W/cc"

failed=0
for chip in "${chips[@]}"; do
    case "$chip" in
        arm64)  export NDK_TARGET=aarch64-linux-android24     QEMU=qemu-aarch64-static ;;
        armv7)  export NDK_TARGET=armv7a-linux-androideabi24  QEMU=qemu-arm-static ;;
        x86_64) export NDK_TARGET=x86_64-linux-android24      QEMU=qemu-x86_64-static
                [ "$(uname -m)" = x86_64 ] && QEMU= ;;
    esac
    if [ -n "$QEMU" ] && ! command -v "$QEMU" > /dev/null; then
        echo "$chip: $QEMU is missing (install qemu-user-static)"
        failed=1
        continue
    fi
    echo "== $chip"
    CC="$W/cc" bash "$SUITE" || failed=1
done
exit $failed
