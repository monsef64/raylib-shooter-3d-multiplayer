#!/usr/bin/env bash
# Build the offline Android APK (no Steamworks) with the NDK toolchain.
# The game boots into an offline bot match with on-screen touch controls.
#
# Packaging notes (learned from v1.4.0's "App not installed" failures):
#  * FAT APK: both arm64-v8a and armeabi-v7a libraries, so 32-bit-only
#    devices can install it too (arm64-only gave INSTALL_FAILED_NO_MATCHING_ABIS).
#  * minSdk 21 in the manifest, so pre-Android-8 phones are covered.
#  * Native libraries are stored UNCOMPRESSED (zip -0) and aligned to a
#    16 KB page size (zipalign -P 16). Android 15+ devices with 16 KB pages
#    refuse to install APKs whose .so files are not 16 KB aligned; with
#    extractNativeLibs=false the system memory-maps them directly.
#
# Requires: ANDROID_SDK_ROOT (or ANDROID_HOME) with build-tools 35+, a
# platform android.jar, ANDROID_NDK_HOME (r25+), and Java (keytool) for the
# throwaway debug signing key.
set -euo pipefail
cd "$(dirname "$0")/.."

SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}"
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK:-}}"
[ -n "$SDK" ] || { echo "ANDROID_SDK_ROOT is not set" >&2; exit 1; }
[ -n "$NDK" ] || { echo "ANDROID_NDK_HOME is not set" >&2; exit 1; }

ABIS="${ANDROID_ABIS:-arm64-v8a}"
MIN_API="${ANDROID_MIN_API:-21}"     # native compile floor (matches manifest)
JAR_API="${ANDROID_API:-35}"         # platform jar used by aapt2
BT="$(ls -d "$SDK"/build-tools/*/ | sort -V | tail -1)"
ANDROID_JAR="$SDK/platforms/android-$JAR_API/android.jar"
[ -f "$ANDROID_JAR" ] || ANDROID_JAR="$(ls "$SDK"/platforms/*/android.jar | sort -V | tail -1)"
echo "SDK=$SDK NDK=$NDK ABIS=$ABIS minApi=$MIN_API jar=$ANDROID_JAR build-tools=$BT"
READ_ELF="$(find "$NDK/toolchains/llvm/prebuilt" -maxdepth 5 -name llvm-readelf -type f 2>/dev/null | head -1)"
if [ -z "$READ_ELF" ] || [ ! -x "$READ_ELF" ]; then
    READ_ELF="$(command -v llvm-readelf || command -v readelf || true)"
fi
echo "::warning::readelf tool: ${READ_ELF:-NOT FOUND}"

OUT="dist-android"
rm -rf "$OUT"
mkdir -p "$OUT/lib"

for ABI in $ABIS; do
    BUILD_DIR="build-android-$ABI"
    cmake -B "$BUILD_DIR" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI="$ABI" \
        -DANDROID_PLATFORM="android-$MIN_API" \
        -DPLATFORM=Android \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384" \
        -DUSE_STEAMWORKS=OFF
    cmake --build "$BUILD_DIR" -j
    SO="$(find "$BUILD_DIR" -name 'libblockyard3d.so' | head -1)"
    [ -n "$SO" ] || { echo "libblockyard3d.so not found for $ABI" >&2; exit 1; }
    # Gate: every LOAD segment of the arm64 library must be 16 KB aligned,
    # or Android 15+ (16 KB pages) rejects the APK at install time.
    # Diagnostics go to workflow annotations so they are visible in the API.
    if [ "$ABI" = "arm64-v8a" ] && [ -n "$READ_ELF" ] && [ -x "$READ_ELF" ]; then
        ALIGNMENTS="$("$READ_ELF" -lW "$SO" 2>/dev/null | awk '$1=="LOAD" {print $NF}' | tr '\n' ' ')"
        echo "::warning::$ABI LOAD segment alignments: $ALIGNMENTS"
        for align in $ALIGNMENTS; do
            if [ "$((align))" -lt 16384 ]; then
                echo "::error::LOAD alignment $align < 16KB in $SO (all: $ALIGNMENTS) - refusing to package a misaligned library"
                exit 1
            fi
        done
    fi
    mkdir -p "$OUT/lib/$ABI"
    cp "$SO" "$OUT/lib/$ABI/libblockyard3d.so"
    echo "staged $ABI: $SO"
done

# Base APK with manifest + game assets (sfx wavs), then STORE the native libs
# uncompressed (zip -0), aligned to 16 KB pages, and extracted at install
# time (extractNativeLibs=true in the manifest) for maximum compatibility.
"$BT/aapt2" link -o "$OUT/base.apk" -I "$ANDROID_JAR" \
    --manifest android/AndroidManifest.xml --min-sdk-version "$MIN_API" \
    --target-sdk-version 35 -A assets
(cd "$OUT" && zip -0 -qr base.apk lib)

# 16 KB page alignment for every .so (Android 15+ requirement), then verify.
"$BT/zipalign" -f -P 16 -v 4 "$OUT/base.apk" "$OUT/aligned.apk"
"$BT/zipalign" -c -P 16 -v 4 "$OUT/aligned.apk"

# Signing: CI provides a STABLE release keystore via GitHub Secrets
# (ANDROID_KEYSTORE_B64/PASSWORD/ALIAS) so updates install over previous
# versions. Local builds without it fall back to an ephemeral debug key.
SIGN_ARGS=()
if [ -n "${ANDROID_KEYSTORE_B64:-}" ]; then
    KEYSTORE="$OUT/release.keystore"
    printf '%s' "$ANDROID_KEYSTORE_B64" | base64 -d > "$KEYSTORE"
    KEY_ALIAS="${ANDROID_KEY_ALIAS:-blockyard}"
    echo "signing with release keystore (alias $KEY_ALIAS)"
    SIGN_ARGS+=(--ks "$KEYSTORE" --ks-type PKCS12 --ks-key-alias "$KEY_ALIAS"
                --ks-pass "pass:${ANDROID_KEYSTORE_PASSWORD:-}"
                --key-pass "pass:${ANDROID_KEYSTORE_PASSWORD:-}")
else
    KEYSTORE="$OUT/debug.keystore"
    if [ ! -f "$KEYSTORE" ]; then
        keytool -genkeypair -keystore "$KEYSTORE" -storepass android \
            -alias androiddebugkey -keypass android -keyalg RSA -keysize 2048 \
            -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
    fi
    echo "signing with ephemeral debug key (local build)"
    SIGN_ARGS+=(--ks "$KEYSTORE" --ks-pass pass:android --key-pass pass:android)
fi
# v1+v2+v3: v1 keeps API 21-23 devices installable, v2/v3 for modern ones.
"$BT/apksigner" sign "${SIGN_ARGS[@]}" \
    --v1-signing-enabled true --v2-signing-enabled true --v3-signing-enabled true \
    --out "$OUT/blockyard3d-android.apk" "$OUT/aligned.apk"
"$BT/apksigner" verify --verbose --print-certs "$OUT/blockyard3d-android.apk" | head -8
echo "APK built: $OUT/blockyard3d-android.apk ($(stat -c%s "$OUT/blockyard3d-android.apk") bytes)"
