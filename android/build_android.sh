#!/usr/bin/env bash
# Builds PinguusPocket.apk (arm64 phones + x86_64 emulator) with the Android
# SDK + NDK, no Gradle: raylib from source, the native app, the Java activity,
# then aapt2 / d8 / zipalign / apksigner.
#   bash build_android.sh            build
#   bash build_android.sh install    build and install on the phone / emulator (adb)
set -e
cd "$(dirname "$0")"
HERE="$(pwd)"
SDK="${ANDROID_HOME:-$LOCALAPPDATA/Android/Sdk}"
NDK="$SDK/ndk/android-ndk-r27c"
BT="$SDK/build-tools/34.0.0"
JAR="$SDK/platforms/android-36/android.jar"
JDK="${JAVA_HOME:-/c/Program Files/Eclipse Adoptium/jdk-17.0.18.8-hotspot}"
export JAVA_HOME="$JDK"; export PATH="$JDK/bin:$PATH"
PY="${PYTHON:-python}"
API=29
RL="$HERE/deps/raylib-5.5/src"
GLUE="$NDK/sources/android/native_app_glue"
TC="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin"
OUT="$HERE/build_apk"
mkdir -p "$OUT"

for ABI in arm64-v8a x86_64; do
    case $ABI in arm64-v8a) TRIPLE=aarch64-linux-android ;; x86_64) TRIPLE=x86_64-linux-android ;; esac
    CC="$TC/clang.exe --target=$TRIPLE$API"
    CXX="$TC/clang++.exe --target=$TRIPLE$API"
    O="$OUT/obj/$ABI"; mkdir -p "$O"
    FLAGS="-O2 -fPIC -DPLATFORM_ANDROID -DGRAPHICS_API_OPENGL_ES2 -I$RL -I$RL/external/glfw/include -I$GLUE -ffunction-sections -fdata-sections"
    # raylib (once per ABI)
    if [ ! -f "$O/libraylib.a" ]; then
        echo "[raylib $ABI]"
        for f in rcore rshapes rtextures rtext rmodels raudio utils; do $CC -std=c99 $FLAGS -c "$RL/$f.c" -o "$O/$f.o"; done
        $CC -std=c99 $FLAGS -c "$GLUE/android_native_app_glue.c" -o "$O/glue.o"
        "$TC/llvm-ar.exe" rcs "$O/libraylib.a" "$O"/rcore.o "$O"/rshapes.o "$O"/rtextures.o "$O"/rtext.o "$O"/rmodels.o "$O"/raudio.o "$O"/utils.o "$O"/glue.o
    fi
    echo "[app $ABI]"
    $CXX -std=c++20 $FLAGS -Wno-unused-function -c src/pads.cpp -o "$O/pads.o"
    $CXX -std=c++20 $FLAGS -c src/media_android.cpp -o "$O/media.o"
    mkdir -p "$OUT/apk/lib/$ABI"
    $CXX -shared -o "$OUT/apk/lib/$ABI/libpinguuspocket.so" "$O/pads.o" "$O/media.o" "$O/libraylib.a" \
        -u ANativeActivity_onCreate -static-libstdc++ -Wl,--gc-sections -Wl,--no-undefined -Wl,-z,max-page-size=16384 \
        -landroid -llog -lEGL -lGLESv2 -lOpenSLES -lmediandk -lm
done

echo "[resources]"
rm -rf "$OUT/res"; cp -r res_static "$OUT/res"   # the Pinguus logo: icons made from ../Pinguus_Logo*.png
rm -rf "$OUT/res_c"; mkdir -p "$OUT/res_c"
"$BT/aapt2.exe" compile --dir "$OUT/res" -o "$OUT/res_c/res.zip"
"$BT/aapt2.exe" link -o "$OUT/base.apk" -I "$JAR" --manifest AndroidManifest.xml "$OUT/res_c/res.zip" --min-sdk-version 29 --target-sdk-version 34 ${DEBUG:+--debug-mode}

echo "[java]"
rm -rf "$OUT/classes"; mkdir -p "$OUT/classes" "$OUT/dex"
"$JDK/bin/javac.exe" -source 8 -target 8 -classpath "$JAR" -d "$OUT/classes" java/com/viron/pinguuspocket/*.java 2>&1 | grep -v "warning: \[options\]" || true
"$BT/d8.bat" --release --min-api 29 --lib "$JAR" --output "$OUT/dex" $(find "$OUT/classes" -name "*.class")

echo "[apk]"
"$PY" - "$OUT" <<'PYEOF'
import sys, zipfile, os
out = sys.argv[1]
src = os.path.join(out, "base.apk"); dst = os.path.join(out, "unsigned.apk")
with zipfile.ZipFile(src) as zi, zipfile.ZipFile(dst, "w") as zo:
    for it in zi.infolist(): zo.writestr(it, zi.read(it.filename))
    zo.write(os.path.join(out, "dex", "classes.dex"), "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
    for root, _, files in os.walk(os.path.join(out, "apk", "lib")):
        for f in files:
            p = os.path.join(root, f)
            zo.write(p, os.path.relpath(p, os.path.join(out, "apk")).replace("\\", "/"), compress_type=zipfile.ZIP_STORED)
PYEOF
"$BT/zipalign.exe" -f -p 16 "$OUT/unsigned.apk" "$OUT/aligned.apk"
KS="$HERE/debug.keystore"
if [ ! -f "$KS" ]; then
    "$JDK/bin/keytool.exe" -genkeypair -keystore "$KS" -storepass android -keypass android -alias pads -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Pinguus Pocket" >/dev/null
fi
"$BT/apksigner.bat" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android --out "$HERE/PinguusPocket.apk" "$OUT/aligned.apk"
ls -la "$HERE/PinguusPocket.apk"
echo "Done: PinguusPocket.apk"
if [ "$1" = "install" ]; then "$SDK/platform-tools/adb.exe" install -r "$HERE/PinguusPocket.apk"; fi
