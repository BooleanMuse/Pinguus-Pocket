<p align="center"><img src="Pinguus_Logo.png" width="160" alt="Pinguus Pocket logo"></p>

# PINGUUS POCKET

**48 pads, each one a clip — its sound AND its picture. Play, record a loop, get a YTPMV video.**
**48 pads, cada uno un clip — su sonido Y su imagen. Toca, graba un loop, sale un video YTPMV.**

Android · Windows · Web — works with the Teenage Engineering **EP-133 K.O. II** (MIDI + sending / bringing samples).

### ▶ [Website + manual / Sitio + manual](https://booleanmuse.github.io/Pinguus-Pocket/) · [Play it in the browser / Úsalo en el navegador](https://booleanmuse.github.io/Pinguus-Pocket/app/) · [Downloads / Descargas](https://github.com/BooleanMuse/Pinguus-Pocket/releases/latest)

| | |
|---|---|
| **Pads** | 4 groups × 12 pads in the K.O. II order (7 8 9 / 4 5 6 / 1 2 3 / . 0 E) |
| **Video** | every pad is a box in the video: grid templates, layers, transparent PNG / GIF, YTPMV looks, VIDEO FX |
| **Sound** | trim, tune, loop in time, filters, crush, echo, room + GLITCH (granular, slice shuffle, tape stop, ring mod, CD skips) |
| **Clips** | files, camera, microphone, live camera, grab another app, YouTube, random clips from the Internet Archive |
| **EP-133 K.O. II** | play Pocket from it (or it from Pocket), clock sync, send samples to its pads (raw or with the audio FX), UNDO, bring its sounds back |
| **Export** | MP4 16:9 / 9:16 / 1:1, a loop or the whole song, or a LIVE TAKE |

## Build / Compilar
- **Windows** — MSYS2 mingw64 with raylib: `android\build_pc.bat`
- **Android** — Android SDK (build-tools 34, platform 36), NDK r27c, JDK 17, Python 3: `bash android/build_android.sh`
- **Web** — Emscripten SDK (`EMSDK_DIR`): `bash android/build_web.sh`

Details in [android/README.md](android/README.md).

## License / Licencia
MIT © 2026 Skarmuse — third-party parts keep their licenses (see [LICENSE](LICENSE)).
The K.O. II support uses the unofficial community notes of [kmorrill/ep-series-sysex](https://github.com/kmorrill/ep-series-sysex). Not affiliated with Teenage Engineering.
