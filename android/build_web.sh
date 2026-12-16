#!/usr/bin/env bash
# Builds Pinguus Pocket for the browser (WebAssembly, the same C++ / raylib code
# as the phone): raylib 5.5 from deps/, the app, web/pocket.js (files, YouTube
# grab, random clips, MP4 writer) and web/shell.html -> web/site/
#   bash build_web.sh          build
#   bash build_web.sh serve    build and serve web/site on http://localhost:8080
#   bash build_web.sh test     build, then the self test in headless Edge (clips of
#                              web/test_clips, copied into web/site/_test only while it runs)
# Upload everything in web/site to Neocities (index.html, index.js, index.wasm, icon.png).
set -e
cd "$(dirname "$0")"
EMSDK_DIR="${EMSDK_DIR:-/m/emsdk}"
NODE_DIR=$(ls -d "$EMSDK_DIR"/node/*/ | head -1)
PY_DIR=$(ls -d "$EMSDK_DIR"/python/*/ | head -1)
export EMSDK="$EMSDK_DIR" EM_CONFIG="$EMSDK_DIR/.emscripten" EMSDK_PYTHON="${PY_DIR}python.exe"
export PATH="$EMSDK_DIR/upstream/emscripten:${NODE_DIR}bin:$NODE_DIR:$PATH"
RL="deps/raylib-5.5/src"
O="build_web"; OUT="web/site"
mkdir -p "$O" "$OUT"
FLAGS="-O2 -DPLATFORM_WEB -DGRAPHICS_API_OPENGL_ES2 -I$RL"
if [ ! -f "$O/libraylib.a" ]; then
    echo "[raylib web]"
    for f in rcore rshapes rtextures rtext rmodels raudio utils; do emcc -std=gnu99 $FLAGS -c "$RL/$f.c" -o "$O/$f.o"; done
    emar rcs "$O/libraylib.a" "$O"/rcore.o "$O"/rshapes.o "$O"/rtextures.o "$O"/rtext.o "$O"/rmodels.o "$O"/raudio.o "$O"/utils.o
fi
echo "[app]"
em++ -std=c++20 $FLAGS -Wno-unused-function -c src/pads.cpp -o "$O/pads.o"
em++ -std=c++20 $FLAGS -c src/media_web.cpp -o "$O/media.o"
echo "[link]"
em++ "$O/pads.o" "$O/media.o" "$O/libraylib.a" -o "$OUT/index.html" \
    -sUSE_GLFW=3 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2gb -sSTACK_SIZE=1mb -sFORCE_FILESYSTEM=1 -lidbfs.js \
    -sEXPORTED_FUNCTIONS=_main,_malloc,_free,_pp_media,_pp_picked,_pp_mic,_pp_toast,_pp_midi_bytes,_pp_midi_name \
    -sEXPORTED_RUNTIME_METHODS=FS,stringToNewUTF8,UTF8ToString,HEAPU8,HEAP32,HEAPF32,addRunDependency,removeRunDependency \
    --pre-js web/pocket.js --shell-file web/shell.html
cp ../Pinguus_Logo_Transparent.png "$OUT/icon.png"
ls -la "$OUT"
# the zip to upload (Neocities): made fresh every build, only the 4 files of the site
rm -f web/PinguusPocket_web.zip
"$SYSTEMROOT/System32/tar.exe" -a -c -f web/PinguusPocket_web.zip -C "$OUT" index.html index.js index.wasm icon.png
echo "Done: $OUT (+ web/PinguusPocket_web.zip)"
if [ "$1" = "serve" ]; then cd "$OUT" && "${PY_DIR}python.exe" -m http.server 8080; fi
if [ "$1" = "test" ]; then
    EDGE="${EDGE:-/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe}"
    T="$(pwd)/build_web/test"; rm -rf "$T"; mkdir -p "$T"
    mkdir -p "$OUT/_test"; cp web/test_clips/* "$OUT/_test/"
    "${PY_DIR}python.exe" -m http.server 8189 --directory "$OUT" > "$T/server.log" 2>&1 &
    SRV=$!
    sleep 2
    run() { timeout "$2" "$EDGE" --headless=new --user-data-dir="$T/profile_$1" --window-size=1600,720 --use-angle=swiftshader --enable-unsafe-swiftshader         --autoplay-policy=no-user-gesture-required --use-fake-ui-for-media-stream $3         --enable-logging=stderr --v=0 --no-first-run "http://localhost:8189/index.html?$1" > "$T/${1//&/_}.log" 2>&1 || true; }
    # no test grabs the screen (headless Edge can pick the real desktop): the phone way
    # (a made-up microphone + the thumbnail) and the magenta frame finder on a made-up picture
    run test 240; run "grabtest&nodisplay" 60 --use-fake-device-for-media-stream; run markertest 30
    kill $SRV 2>/dev/null || true
    rm -rf "$OUT/_test" "$T"/profile_*
    for f in test grabtest_nodisplay markertest; do echo "== $f"; grep -ho '"TEST: [^"]*"' "$T/$f.log" | grep -v "TEST: frame data" | sed 's/^"TEST: //; s/"$//'; done
    grep -q 'TEST: DONE' "$T/test.log" && echo "SELF TEST FINISHED" || echo "SELF TEST DID NOT FINISH"
fi
