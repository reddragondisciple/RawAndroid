#!/usr/bin/env bash
# Builds the standalone GPU stacking benchmark for Android arm64-v8a and prints
# how to run it on a connected device. Tested with NDK r28c (28.2.13676358).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}"
if [ -z "$NDK" ]; then
    for cand in "$HOME/Android/Sdk/ndk/"* /opt/android-ndk*; do
        [ -d "$cand/toolchains/llvm" ] && NDK="$cand"
    done
fi
if [ -z "$NDK" ] || [ ! -d "$NDK/toolchains/llvm" ]; then
    echo "Android NDK not found; set ANDROID_NDK_HOME" >&2
    exit 1
fi
HOST_TAG="linux-x86_64"
CXX="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/bin/aarch64-linux-android29-clang++"
OUT="${1:-/tmp/astro-gpu-bench-arm64}"
"$CXX" -O2 -std=c++17 -DASTRO_HAVE_VULKAN -DASTRO_HAVE_GLES \
    -I"$ROOT/astro/core/include" -I"$ROOT/astro/core/src" \
    -fPIE -pie \
    "$ROOT/astro/android/bench_gpu.cpp" \
    "$ROOT/astro/core/src/stack.cpp" \
    "$ROOT/astro/core/src/stack_vulkan.cpp" \
    "$ROOT/astro/core/src/stack_gles.cpp" \
    "$ROOT/astro/core/src/canvas.cpp" \
    -lvulkan -lEGL -lGLESv3 -lm -o "$OUT"
echo "built $OUT"
echo "Deploy and run:"
echo "  adb push \"$OUT\" /data/local/tmp/astro_bench_bin"
echo "  adb push \"$NDK/toolchains/llvm/prebuilt/$HOST_TAG/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so\" /data/local/tmp/libc++_shared.so"
echo "  adb shell 'cd /data/local/tmp && chmod +x astro_bench_bin && LD_LIBRARY_PATH=/data/local/tmp ./astro_bench_bin /data/local/tmp/astro_bench 8 6024 4024'"
