#!/usr/bin/env bash
# GlassTheater P1a hello-world 打包脚本(免 gradle,与壳 App app/build.sh 管线同构)。
#
# 依赖:
#   * Android SDK(aapt/zipalign/apksigner/platforms)
#   * NDK r27(clang;含 sources/android/native_app_glue)
#   * OpenXR Khronos loader 动态库 libopenxr_loader.so(arm64),二选一:
#       a) OPENXR_LOADER_SO 指向现成 .so
#       b) OPENXR_SDK_SOURCE_DIR 指向 OpenXR-SDK-Source(release-1.1.46)源码树,
#          本脚本用 cmake+NDK 工具链现编 loader(cmake 交叉参数见 BUILDING.md Android 节)
#   * OpenXR 头文件:OPENXR_INCLUDE_DIR(通常即 OpenXR-SDK-Source/specification/……
#     或 OpenXR-SDK/include;monado 树内 vendored 副本也可:
#     apk_work/monado_study/monado/src/external/openxr_includes)
#
# 本机(Z Flip5/Termux)无 NDK —— 在 CI 或桌面机执行;产物 hello-gt-debug.apk。
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/app/src"

SDK="${ANDROID_HOME:?需要 ANDROID_HOME}"
NDK="${ANDROID_NDK_HOME:?需要 ANDROID_NDK_HOME}"
API=26
ABI=arm64-v8a
INC="${OPENXR_INCLUDE_DIR:?需要 OPENXR_INCLUDE_DIR(monado vendored 或 OpenXR-SDK/include)}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

CC="$NDK/toolchains/llvm/prebuilt/bin/clang"
CC="$NDK"/toolchains/llvm/prebuilt/*/bin/clang   # glob 展开 host 目录
CFLAGS="-target aarch64-linux-android$API -O2 -Wall \
  -DXR_USE_PLATFORM_ANDROID -DXR_USE_GRAPHICS_API_OPENGL_ES \
  -I$NDK/sources/android/native_app_glue -I$INC"

# ---- loader .so ----
LOADER="${OPENXR_LOADER_SO:-$WORK/libopenxr_loader.so}"
if [ ! -f "$LOADER" ]; then
  SD="${OPENXR_SDK_SOURCE_DIR:?未提供 OPENXR_LOADER_SO 时需要 OPENXR_SDK_SOURCE_DIR(OpenXR-SDK-Source 树)}"
  cmake -S "$SD" -B "$WORK/loader-build" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-$API \
    -DBUILD_LOADER=ON -DBUILD_API_LAYERS=OFF -DBUILD_TESTS=OFF -DBUILD_CONFORMANCE_TESTS=OFF \
    -DBUILD_WITH_SYSTEM_JSONCPP=OFF -DBUILD_WITH_WERROR=OFF -DPRESENTATION_BACKEND=xlib
  cmake --build "$WORK/loader-build" --target openxr_loader -j4
  LOADER="$(find "$WORK/loader-build" -name 'libopenxr_loader.so' | head -1)"
fi

# ---- native 编译与链接 ----
mkdir -p "$WORK/obj" "$WORK/lib/$ABI"
$CC $CFLAGS -c "$NDK/sources/android/native_app_glue/android_native_app_glue.c" -o "$WORK/obj/glue.o"
$CC $CFLAGS -c "$SRC/hello_gt.c" -o "$WORK/obj/hello_gt.o"
$CC -target aarch64-linux-android$API -shared -Wl,--no-undefined -Wl,-soname,libhello_gt.so \
  "$WORK/obj/hello_gt.o" "$WORK/obj/glue.o" \
  -lEGL -lGLESv3 -landroid -llog -L"$(dirname "$LOADER")" -lopenxr_loader \
  -o "$WORK/lib/$ABI/libhello_gt.so"
cp "$LOADER" "$WORK/lib/$ABI/"

# ---- aapt 打包 → 对齐 → 签名 ----
PLATFORM="$(ls "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)"
BT="$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)"
"$BT/aapt" package -f -M "$SRC/main/AndroidManifest.xml" -I "$PLATFORM" -F "$WORK/base.apk"
(cd "$WORK" && zip -qr base.apk lib)
"$BT/zipalign" -P 16 -f 4 "$WORK/base.apk" "$WORK/aligned.apk"

KS="$HERE/../tools/glasstheater-debug.keystore"
if [ ! -f "$KS" ]; then
  keytool -genkeypair -keystore "$KS" -alias glasstheater -keyalg RSA -keysize 2048 \
    -validity 10000 -storepass glasstheater -keypass glasstheater \
    -dname "CN=GlassTheater Debug,O=GlassTheater,C=CN"
fi
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:glasstheater --ks-key-alias glasstheater \
  --key-pass pass:glasstheater --out "$HERE/hello-gt-debug.apk" "$WORK/aligned.apk"
"$BT/apksigner" verify "$HERE/hello-gt-debug.apk"
echo "[OK] $HERE/hello-gt-debug.apk"
