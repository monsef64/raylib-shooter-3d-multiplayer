#!/usr/bin/env bash
# Build the offline Android APK (no Steamworks) with the NDK toolchain.
# The game boots into an offline bot match with on-screen touch controls.
#
# Requires: ANDROID_SDK_ROOT (or ANDROID_HOME) with build-tools + a platform
# android.jar, ANDROID_NDK_HOME pointing at an NDK (r25+). Java (keytool) is
# needed only to create the throwaway debug signing key.
set -euo pipefail
cd "$(dirname "$0")/.."

SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}"
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK:-}}"
[ -n "$SDK" ] || { echo "ANDROID_SDK_ROOT is not set" >&2; exit 1; }
[ -n "$NDK" ] || { echo "ANDROID_NDK_HOME is not set" >&2; exit 1; }

ABI="${ANDROID_ABI:-arm64-v8a}"
API="${ANDROID_API:-26}"
BT="$(ls -d "$SDK"/build-tools/*/ | sort -V | tail -1)"
ANDROID_JAR="$SDK/platforms/android-$API/android.jar"
[ -f "$ANDROID_JAR" ] || ANDROID_JAR="$(ls "$SDK"/platforms/*/android.jar | sort -V | tail -1)"
echo "SDK=$SDK NDK=$NDK ABI=$ABI API=$API build-tools=$BT jar=$ANDROID_JAR"

cmake -B build-android -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="$ABI" \
    -DANDROID_PLATFORM="android-$API" \
    -DPLATFORM=Android \
    -DCMAKE_BUILD_TYPE=Release \
    -DUSE_STEAMWORKS=OFF
cmake --build build-android -j

SO="$(find build-android -name 'libblockyard3d.so' | head -1)"
[ -n "$SO" ] || { echo "libblockyard3d.so not found" >&2; exit 1; }

OUT="dist-android"
rm -rf "$OUT"
mkdir -p "$OUT/lib/$ABI"
cp "$SO" "$OUT/lib/$ABI/libblockyard3d.so"

# Base APK with manifest + game assets (sfx wavs), then add the native lib.
"$BT/aapt2" link -o "$OUT/base.apk" -I "$ANDROID_JAR" \
    --manifest android/AndroidManifest.xml -A assets
(cd "$OUT" && zip -qr base.apk "lib/$ABI/libblockyard3d.so")

"$BT/zipalign" -f 4 "$OUT/base.apk" "$OUT/aligned.apk"

KEYSTORE="$OUT/debug.keystore"
if [ ! -f "$KEYSTORE" ]; then
    keytool -genkeypair -keystore "$KEYSTORE" -storepass android \
        -alias androiddebugkey -keypass android -keyalg RSA -keysize 2048 \
        -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi
"$BT/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
    --out "$OUT/blockyard3d-android.apk" "$OUT/aligned.apk"
"$BT/apksigner" verify --verbose "$OUT/blockyard3d-android.apk" | head -5
echo "APK built: $OUT/blockyard3d-android.apk ($(stat -c%s "$OUT/blockyard3d-android.apk") bytes)"
