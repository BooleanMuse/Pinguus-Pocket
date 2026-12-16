// ============================================================================
// Pinguus Pocket — the pocket sampler of Pinguus MV (Android, raylib).
//
// (also in the browser: build_web.sh, web/pocket.js)
//
// 16 pads, each one a clip (its sound and its picture). Tap a pad and it
// plays and lights up in the video. REC records what you play into a loop
// pattern (A-H, chained into a song), every pad has its sound effects and its
// YTPMV look, the boxes are placed freely in the video, and VIDEO writes an
// MP4 to save or share.
//
// Everything is drawn in a logical screen (1600x720 lying, 720x1600 standing)
// scaled to the phone, which can turn at any time. The same code runs on the
// PC (for testing) with the mouse as a finger.
// ============================================================================
#include "raylib.h"
#include "engine.h"
#include "look.h"
#include "rack.h"
#include "../../src/Midi.h"
#include "../../src/Analysis.h"
#include "../../src/Stretch.h"
#include "../../src/Json.h"
#include "../../src/Ui.h"
#include "media.h"
#include "logo_png.h"
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#include "../deps/raylib-5.5/src/external/stb_image.h"   // raylib's copy, only for GIFs frame by frame
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <memory>
#include <deque>
#include <functional>
#include <fstream>
#include <sstream>
#include <ctime>
#include <chrono>
#include <filesystem>
#include <map>
#include <random>

#if defined(PLATFORM_ANDROID)
#include <jni.h>
#include <android_native_app_glue.h>
#include <android/log.h>
#include <android/sensor.h>
#include <android/looper.h>
#include <sys/stat.h>
extern "C" struct android_app* GetAndroidApp(void);
#elif defined(PLATFORM_WEB)
#include <emscripten.h>
#include <sys/stat.h>
#else
#include "../../src/Platform.h"
extern std::string g_ffmpeg, g_ffprobe;
#endif

static float LW = 1600, LH = 720;   // logical screen (swapped when the phone stands)
static bool g_portrait = false;

// ---------------------------------------------------------------- self test state (see the end)
struct TestState { bool on = false; std::string out; std::vector<std::string> clips; int step = 0; double t0 = 0; std::string log; };
static TestState g_test;
static std::string g_testLog;

// ---------------------------------------------------------------- files
static std::string g_data;   // where the project lives (with a trailing slash)
static bool ReadAllFile(const std::string& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::stringstream ss; ss << f.rdbuf(); out = ss.str(); return true;
}
static bool WriteAllFile(const std::string& p, const std::string& d) {
    std::ofstream f(p, std::ios::binary);
    if (!f) return false;
    f.write(d.data(), (std::streamsize)d.size()); return (bool)f;
}
static std::string BaseNameOf(const std::string& p) {
    size_t s = p.find_last_of("/\\"); std::string b = s == std::string::npos ? p : p.substr(s + 1);
    size_t d = b.find_last_of('.'); if (d != std::string::npos) b = b.substr(0, d);
    size_t u = b.find('_');   // files copied from the phone's picker start with "<number>_"
    if (u >= 10 && u != std::string::npos && b.find_first_not_of("0123456789") == u) b = b.substr(u + 1);
    return b;
}
static std::string ExtLower(const std::string& p) { size_t d = p.find_last_of('.'); std::string e = d == std::string::npos ? "" : p.substr(d); for (auto& c : e) c = (char)tolower((unsigned char)c); return e; }

// ---------------------------------------------------------------- platform: files, camera, microphone, saving
static std::mutex g_pickM;
static std::vector<std::string> g_picked;   // files chosen / recorded, waiting to become pads
static int g_pickFor = -1;                  // pad that asked (-1 = the next empty pads)
static int g_picFor = -1;                   // pad waiting for a PICTURE (its sound stays)
static std::atomic<int> g_micState{ 0 };    // 0 off, 1 recording (set by Java on the phone)
static std::string g_toast; static double g_toastUntil = 0;
static void Toast(const std::string& s, double secs = 2.5) { g_toast = s; g_toastUntil = GetTime() + secs; }

// ---- the phone's own things (Pinguus Pocket more than the web): MIDI, motion, force, vibration, live camera, grab
struct PhoneSettings { bool force = true, tilt = false, shake = false, vibrate = true; };
static PhoneSettings g_phone;
static RackSettings g_rackUser;              // VIDEO FX (the phone): what the user set
static Rack g_rackLive, g_rackExp;           // the one on screen, the one of the video export
struct MidiEvt { bool on; int note, vel; };
static std::mutex g_phoneM;                  // MIDI, toasts and names come from Java threads
static std::vector<MidiEvt> g_midiQ;
static std::string g_midiName, g_jToast;
static bool g_midiNameNew = false;
static float g_acc[3] = { 0, 9.81f, 0 };    // the accelerometer (m/s2)
static double g_shakeUntil = 0;
static std::mutex g_camM;                    // the live camera's last picture (RGB)
static std::vector<uint8_t> g_camRGB;
static int g_camW = 0, g_camH = 0, g_camSeq = 0, g_camSeen = 0;
static std::atomic<int> g_grabState{ 0 };    // 1 while another app is being grabbed
static bool g_phoneMenu = false;            // PHONE settings (the logo opens it)
static int g_testN = 0;
static std::string g_testName;
static void PushMidi(bool on, int note, int vel) { std::lock_guard<std::mutex> l(g_phoneM); g_midiQ.push_back({ on, note, vel }); }

// ---- MIDI in from any platform (PC winmm, Android MidiHub, web WebMIDI): raw bytes, any thread.
// Notes go to the pads, clock / start / stop to the tempo follower, SysEx to the KO II client.
static double HostTime() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct ClockEvt { uint8_t b; double t; };
static std::vector<ClockEvt> g_clockQ;
static std::vector<std::vector<uint8_t>> g_sysexQ;
struct MidiParser { uint8_t run = 0, d[2] = { 0, 0 }; int nd = 0, need = 0; bool sx = false; std::vector<uint8_t> buf; };
static MidiParser g_mp;
extern "C" void MidiIoReceive(const uint8_t* b, int n) {
    double t = HostTime();
    std::lock_guard<std::mutex> l(g_phoneM);
    for (int i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (c >= 0xF8) { if (c == 0xF8 || c == 0xFA || c == 0xFB || c == 0xFC) g_clockQ.push_back({ c, t }); continue; }   // real time, even inside SysEx
        if (c == 0xF0) { g_mp.sx = true; g_mp.buf.assign(1, 0xF0); g_mp.run = 0; continue; }
        if (g_mp.sx) {
            if (c == 0xF7) { g_mp.buf.push_back(0xF7); if (g_sysexQ.size() < 256) g_sysexQ.push_back(g_mp.buf); g_mp.sx = false; continue; }
            if (!(c & 0x80)) { if (g_mp.buf.size() < 200000) g_mp.buf.push_back(c); continue; }
            g_mp.sx = false;   // a status byte ends a broken SysEx
        }
        if (c & 0x80) {
            if (c >= 0xF0) { g_mp.run = 0; continue; }
            g_mp.run = c; g_mp.nd = 0; uint8_t k = c & 0xF0; g_mp.need = (k == 0xC0 || k == 0xD0) ? 1 : 2;
            continue;
        }
        if (!g_mp.run) continue;
        g_mp.d[g_mp.nd++] = c;
        if (g_mp.nd < g_mp.need) continue;
        g_mp.nd = 0;
        uint8_t k = g_mp.run & 0xF0;
        if (k == 0x90 && g_mp.d[1] > 0) g_midiQ.push_back({ true, g_mp.d[0], g_mp.d[1] });
        else if (k == 0x80 || k == 0x90) g_midiQ.push_back({ false, g_mp.d[0], 0 });
    }
}
// MIDI settings: which note plays which pad (LEARN), the clock
static int g_noteMap[128];
// Pocket's pads are the EP-133 K.O. II's: groups A-D, 12 pads each, in its order
// (7 8 9 / 4 5 6 / 1 2 3 / . 0 E, top-left first). Pad i = group i/12, key i%12.
static const int kKoOffs[12] = { 9, 10, 11, 6, 7, 8, 3, 4, 5, 0, 1, 2 };   // its MIDI note in the group (36 = A ".")
static const char* kKoLabel[12] = { "7", "8", "9", "4", "5", "6", "1", "2", "3", ".", "0", "E" };
static int KoNote(int pad) { return 36 + 12 * (pad / 12) + kKoOffs[pad % 12]; }
static int g_group = 0;        // the group on screen (A-D)
static bool g_koFollow = true;     // a KO II pad of another group: Pocket shows that group
static bool g_ytOn = false;                      // the YOUTUBE window (PC + phone)
static std::atomic<bool> g_netBusy{ false };     // a RANDOM search is running
static void RandomArchive();
static bool g_groupVideo = true;   // VIDEO PER GROUP: each group its own layout; the video shows the group playing
static int g_layoutG[4] = { 0, 0, 0, 0 };   // the template of each group
static int64_t g_groupAt = -1;     // engine clock when the group on screen changed (the live video follows it)
static bool g_koLeadGroup = false; // Pocket's A-D also changes the group on the KO II
static bool g_koWithFx = false;    // the sounds go to the KO II WITH their audio FX (rendered), or raw
static std::string g_koName[48];   // what each KO II pad plays (read from it), "" = not known
static int g_koSym[48];            // its sound slot (0 = empty pad, -1 = not known)
static void Ko2SetGroup(int g);
static void SetGroup(int g, bool user);
static bool g_koSound = false; // the switch: POCKET sounds (the KO II plays Pocket) / KO II sounds (Pocket sends it the notes)
static void DefaultNoteMap() { for (int n = 0; n < 128; n++) g_noteMap[n] = -2; for (int i = 0; i < NPAD; i++) g_noteMap[KoNote(i)] = i; }   // -2: other notes play the group on screen
static int g_clockMode = 0;           // 0 off, 1 follow (the KO II leads), 2 Pocket leads (sends clock + start / stop)
static int g_learnPad = -1;           // LEARN: the Pocket pad waiting for a note
static bool g_learn = false;
// where the song is, for the clock sender (written by the audio callback)
static std::atomic<int64_t> g_songSamples{ 0 };
static std::atomic<double> g_songStamp{ 0 };
static std::atomic<bool> g_songPlaying{ false };
static std::atomic<double> g_songBpm{ 120 };
static void CamPushRGB(const uint8_t* rgb, int w, int h) {
    std::lock_guard<std::mutex> l(g_camM);
    g_camRGB.assign(rgb, rgb + (size_t)w * h * 3); g_camW = w; g_camH = h; g_camSeq++;
}
void CamPushRGBExt(const uint8_t* rgb, int w, int h) { CamPushRGB(rgb, w, h); }   // the PC webcam thread

#if defined(PLATFORM_ANDROID)
static void CallActivity(const char* method, const std::string* arg) {
    android_app* app = GetAndroidApp();
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    jobject act = app->activity->clazz;
    jclass cls = env->GetObjectClass(act);
    if (arg) {
        jmethodID mid = env->GetMethodID(cls, method, "(Ljava/lang/String;)V");
        jstring s = env->NewStringUTF(arg->c_str());
        if (mid) env->CallVoidMethod(act, mid, s);
        env->DeleteLocalRef(s);
    } else {
        jmethodID mid = env->GetMethodID(cls, method, "()V");
        if (mid) env->CallVoidMethod(act, mid);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(cls);
    app->activity->vm->DetachCurrentThread();
}
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativePicked(JNIEnv* env, jclass, jstring path) {
    const char* s = env->GetStringUTFChars(path, nullptr);
    { std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(s); }
    env->ReleaseStringUTFChars(path, s);
}
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeMic(JNIEnv*, jclass, jint state) { g_micState = state; }
static void PickMedia() { CallActivity("pickMedia", nullptr); }
static void CaptureVideo() { CallActivity("captureVideo", nullptr); }
static void PickPicture() { CallActivity("pickPicture", nullptr); }
static void TakePhoto() { CallActivity("takePhoto", nullptr); }
static void StartMic() { CallActivity("startMic", nullptr); }
// a blocking download from a worker thread (Java HttpURLConnection); maxBytes: refuse bigger files
static bool HttpGet(const std::string& url, const std::string& path, int64_t maxBytes) {
    android_app* app = GetAndroidApp();
    JNIEnv* env = nullptr;
    bool attached = app->activity->vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK;
    if (attached) app->activity->vm->AttachCurrentThread(&env, nullptr);
    jobject act = app->activity->clazz;
    jclass cls = env->GetObjectClass(act);
    jmethodID mid = env->GetMethodID(cls, "httpGet", "(Ljava/lang/String;Ljava/lang/String;J)Z");
    bool ok = false;
    if (mid) {
        jstring u = env->NewStringUTF(url.c_str()), pth = env->NewStringUTF(path.c_str());
        ok = env->CallBooleanMethod(act, mid, u, pth, (jlong)maxBytes);
        if (env->ExceptionCheck()) { env->ExceptionClear(); ok = false; }
        env->DeleteLocalRef(u); env->DeleteLocalRef(pth);
    }
    env->DeleteLocalRef(cls);
    if (attached) app->activity->vm->DetachCurrentThread();
    return ok;
}
static std::string g_clip; static bool g_clipNew = false;   // the clipboard (Java answers later)
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeClip(JNIEnv* env, jclass, jstring t) {
    const char* c = env->GetStringUTFChars(t, nullptr); std::lock_guard<std::mutex> l(g_phoneM); g_clip = c ? c : ""; g_clipNew = true; env->ReleaseStringUTFChars(t, c);
}
static void AskClipboard() { CallActivity("pasteClip", nullptr); }
static bool g_ytShareOpen = false;   // a link shared from the YouTube app: open the YOUTUBE window
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeShareText(JNIEnv* env, jclass, jstring t) {
    const char* c = env->GetStringUTFChars(t, nullptr); std::lock_guard<std::mutex> l(g_phoneM); g_clip = c ? c : ""; g_clipNew = true; g_ytShareOpen = true; env->ReleaseStringUTFChars(t, c);
}
static void GrabYouTube(const std::string& url) { std::string a = url; CallActivity("grabYouTube", &a); }
static void StartKoMic() { CallActivity("startKoMic", nullptr); }
static void StopMic() { CallActivity("stopMic", nullptr); }
static void SaveVideoAs(const std::string& p) { CallActivity("saveVideoAs", &p); }
static void SaveToGallery(const std::string& p) { CallActivity("saveToGallery", &p); }
static void ShareVideo(const std::string& p) { CallActivity("shareVideo", &p); }
static void Vibrate(int ms) { std::string a = std::to_string(ms); CallActivity("vibrate", &a); }
static void StartCamera(bool front) { std::string a = front ? "front" : "back"; CallActivity("startCamera", &a); }
static void StopCamera() { CallActivity("stopCamera", nullptr); }
static void GrabApp() { CallActivity("grabApp", nullptr); }
static void StopGrab() { CallActivity("stopGrab", nullptr); }
static void FindBtMidi() { CallActivity("findBluetoothMidi", nullptr); }
// MIDI out (to the KO II, or the first device): the activity's midiSend(byte[]); any thread
static bool MidiSend(const uint8_t* d, int n) {
    android_app* app = GetAndroidApp();
    JNIEnv* env = nullptr;
    bool attached = app->activity->vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK;
    if (attached) app->activity->vm->AttachCurrentThread(&env, nullptr);
    jobject act = app->activity->clazz;
    jclass cls = env->GetObjectClass(act);
    jmethodID mid = env->GetMethodID(cls, "midiSend", "([B)Z");
    bool ok = false;
    if (mid) { jbyteArray a = env->NewByteArray(n); env->SetByteArrayRegion(a, 0, n, (const jbyte*)d); ok = env->CallBooleanMethod(act, mid, a); env->DeleteLocalRef(a); }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(cls);
    if (attached) app->activity->vm->DetachCurrentThread();
    return ok;
}
static std::string MidiOutName() { std::lock_guard<std::mutex> l(g_phoneM); return g_midiName; }
static void MidiIoStart() {}
static void MidiIoPoll() {}
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeMidiBytes(JNIEnv* env, jclass, jbyteArray a, jint off, jint n) {
    jbyte* p = env->GetByteArrayElements(a, nullptr);
    MidiIoReceive((const uint8_t*)p + off, n);
    env->ReleaseByteArrayElements(a, p, JNI_ABORT);
}
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeMidi(JNIEnv*, jclass, jint on, jint note, jint vel) { PushMidi(on != 0, note, vel); }
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeMidiName(JNIEnv* env, jclass, jstring name) {
    const char* c = env->GetStringUTFChars(name, nullptr);
    { std::lock_guard<std::mutex> l(g_phoneM); g_midiName = c; g_midiNameNew = true; }
    env->ReleaseStringUTFChars(name, c);
}
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeToast(JNIEnv* env, jclass, jstring msg) {
    const char* c = env->GetStringUTFChars(msg, nullptr);
    { std::lock_guard<std::mutex> l(g_phoneM); g_jToast = c; }
    env->ReleaseStringUTFChars(msg, c);
}
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeGrab(JNIEnv*, jclass, jint state) { g_grabState = state; }
// a camera picture (YUV 4:2:0), turned upright (and mirrored for the front camera), to RGB
extern "C" JNIEXPORT void JNICALL Java_com_viron_pinguuspocket_PocketActivity_nativeCamFrame(JNIEnv* env, jclass, jobject yb, jobject ub, jobject vb,
        jint w, jint h, jint ys, jint uvs, jint uvps, jint rot, jboolean mirror) {
    const uint8_t* Y = (const uint8_t*)env->GetDirectBufferAddress(yb);
    const uint8_t* U = (const uint8_t*)env->GetDirectBufferAddress(ub);
    const uint8_t* V = (const uint8_t*)env->GetDirectBufferAddress(vb);
    if (!Y || !U || !V || w <= 0 || h <= 0) return;
    bool turn = rot == 90 || rot == 270;
    int ow = turn ? h : w, oh = turn ? w : h;
    std::vector<uint8_t> rgb((size_t)ow * oh * 3);
    uint8_t* o = rgb.data();
    for (int oy = 0; oy < oh; oy++) for (int ox = 0; ox < ow; ox++) {
        int mx = mirror ? ow - 1 - ox : ox, sx, sy;
        switch (rot) { case 90: sx = oy; sy = h - 1 - mx; break; case 180: sx = w - 1 - mx; sy = h - 1 - oy; break; case 270: sx = w - 1 - oy; sy = mx; break; default: sx = mx; sy = oy; }
        float yy = Y[sy * ys + sx];
        int ci = (sy / 2) * uvs + (sx / 2) * uvps;
        float u = U[ci] - 128.0f, v = V[ci] - 128.0f;
        *o++ = (uint8_t)std::clamp(yy + 1.402f * v, 0.0f, 255.0f);
        *o++ = (uint8_t)std::clamp(yy - 0.344f * u - 0.714f * v, 0.0f, 255.0f);
        *o++ = (uint8_t)std::clamp(yy + 1.772f * u, 0.0f, 255.0f);
    }
    CamPushRGB(rgb.data(), ow, oh);
}
// the accelerometer, read on the app's thread (the looper calls back while raylib polls)
static ASensorEventQueue* g_sensQ = nullptr;
static const ASensor* g_accSensor = nullptr;
static bool g_sensOn = false;
static int SensorCB(int, int, void*) {
    ASensorEvent ev;
    while (g_sensQ && ASensorEventQueue_getEvents(g_sensQ, &ev, 1) > 0)
        if (ev.type == ASENSOR_TYPE_ACCELEROMETER) { g_acc[0] = ev.acceleration.x; g_acc[1] = ev.acceleration.y; g_acc[2] = ev.acceleration.z; }
    return 1;
}
static void SensorsEnable(bool on) {
    if (!g_sensQ) {
        ASensorManager* sm = ASensorManager_getInstanceForPackage("com.viron.pinguuspocket");
        g_accSensor = sm ? ASensorManager_getDefaultSensor(sm, ASENSOR_TYPE_ACCELEROMETER) : nullptr;
        if (!g_accSensor) return;
        g_sensQ = ASensorManager_createEventQueue(sm, ALooper_forThread(), ALOOPER_POLL_CALLBACK, SensorCB, nullptr);
        if (!g_sensQ) return;
    }
    if (on == g_sensOn) return;
    if (on) { ASensorEventQueue_enableSensor(g_sensQ, g_accSensor); ASensorEventQueue_setEventRate(g_sensQ, g_accSensor, 20000); }
    else ASensorEventQueue_disableSensor(g_sensQ, g_accSensor);
    g_sensOn = on;
}
#elif defined(PLATFORM_WEB)
// The browser side is web/pocket.js (Module.PP): files, camera, microphone,
// YouTube tab grab, random clips from the Internet Archive, saving the video.
extern "C" EMSCRIPTEN_KEEPALIVE void pp_picked(const char* path) { std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(path); }
extern "C" EMSCRIPTEN_KEEPALIVE void pp_mic(int state) { g_micState = state; }
extern "C" EMSCRIPTEN_KEEPALIVE void pp_toast(const char* s) { Toast(s, 4); }
EM_JS(void, js_call, (const char* what, const char* arg), { Module.PP.call(UTF8ToString(what), UTF8ToString(arg)); });
EM_JS(int, js_win_w, (), { return Math.floor(window.innerWidth); });
EM_JS(int, js_win_h, (), { return Math.floor(window.innerHeight); });
EM_JS(int, js_writer_busy, (), { return Module.PP.writerBusy(); });
EM_JS(int, js_pointers, (float* out, int max), { return Module.PP.pollPointers(out, max); });
static void PickMedia() { g_picFor = -1; js_call("pickMedia", ""); }
static void CaptureVideo() { g_picFor = -1; js_call("captureVideo", ""); }
static void PickPicture() { js_call("pickPicture", ""); }
static void TakePhoto() { js_call("takePhoto", ""); }
static void StartMic() { g_picFor = -1; js_call("startMic", ""); }
static void StartKoMic() { g_picFor = -1; js_call("startMic", "EP-133"); }
static void StopMic() { js_call("stopMic", ""); }
static void SaveVideoAs(const std::string& p) { js_call("download", p.c_str()); }
static void SaveToGallery(const std::string& p) { js_call("download", p.c_str()); }
static void ShareVideo(const std::string& p) { js_call("share", p.c_str()); }
static void OpenYouTube() { g_picFor = -1; js_call("youtube", ""); }
static void RandomClip() { g_picFor = -1; js_call("randomClip", ""); }
static void SyncFiles() { js_call("sync", ""); }
static void Vibrate(int) {}
static void StartCamera(bool) {}
static void StopCamera() {}
static void GrabApp() {}
static void StopGrab() {}
static void FindBtMidi() {}
static void SensorsEnable(bool) {}
// WebMIDI (pocket.js): Chrome / Edge / Opera / Firefox; asked for when the KO II tab opens
EM_JS(int, js_midi_send, (const uint8_t* d, int n), { return Module.PP.midiSend(HEAPU8.slice(d, d + n)); });
EM_JS(void, js_midi_start, (), { Module.PP.midiStart(); });
EM_JS(void, js_clock_state, (int mode, int playing, double bpm, double beat), { Module.PP.clockState(mode, playing, bpm, beat); });
static std::string g_webMidiName;
extern "C" EMSCRIPTEN_KEEPALIVE void pp_midi_bytes(const uint8_t* d, int n) { MidiIoReceive(d, n); }
extern "C" EMSCRIPTEN_KEEPALIVE void pp_midi_name(const char* s) { std::lock_guard<std::mutex> l(g_phoneM); g_webMidiName = s; g_midiName = s; g_midiNameNew = true; }
static bool MidiSend(const uint8_t* d, int n) { return js_midi_send(d, n) != 0; }
static std::string MidiOutName() { std::lock_guard<std::mutex> l(g_phoneM); return g_webMidiName; }
static void MidiIoStart() { js_midi_start(); }
static void MidiIoPoll() {}
#else
static void PickMedia() {
    std::vector<std::string> files;
    if (plat::OpenFileDialog("Clips for the pads", "*.mp4 *.mov *.webm *.mkv *.avi *.gif *.png *.jpg *.jpeg *.wav *.mp3 *.ogg *.flac *.m4a", files, true)) {
        std::lock_guard<std::mutex> l(g_pickM);
        for (auto& f : files) g_picked.push_back(f);
    }
}
static void CaptureVideo() { Toast("The camera is on the phone version (here: pick a file)"); PickMedia(); }
static void PickPicture() {
    std::vector<std::string> files;
    bool ok = plat::OpenFileDialog("A picture for the pad", "*.png *.jpg *.jpeg *.gif *.bmp *.mp4 *.mov *.webm *.mkv *.avi", files, false) && !files.empty();
    std::lock_guard<std::mutex> l(g_pickM);
    g_picked.push_back(ok ? files[0] : std::string());
}
static void TakePhoto() { Toast("The camera is on the phone version (here: pick a picture)"); PickPicture(); }
bool PcHttpGet(const std::string& url, const std::string& path, long long maxBytes);   // grab_win.cpp: WinINet
int PcRun(const std::string& cmdline, const std::function<void(const std::string&)>& onLine);   // grab_win.cpp: a program, hidden
static bool HttpGet(const std::string& url, const std::string& path, int64_t maxBytes) { return PcHttpGet(url, path, maxBytes); }
static std::string g_clip; static bool g_clipNew = false;
static void AskClipboard() { const char* c = GetClipboardText(); std::lock_guard<std::mutex> l(g_phoneM); g_clip = c ? c : ""; g_clipNew = true; }
static double g_ytFindUntil = 0;   // OPEN + GRAB: looking for the browser window with the video
static void GrabYouTube(const std::string& url) { OpenURL(url.c_str()); g_ytFindUntil = GetTime() + 25; Toast("Opening YouTube in your browser: Pocket grabs that window when it shows up", 5); }
bool PcMicStart(const std::string& nameHas, const std::string& path);   // grab_win.cpp: WASAPI capture
void PcMicStop();
int PcMicState();
std::string PcMicTake();
static void PcMicBegin(const std::string& dev) {
    plat::MakeDirs(g_data + "media");
    time_t t = time(nullptr); char nb[64]; strftime(nb, sizeof(nb), "%Y%m%d_%H%M%S", localtime(&t));
    std::string path = g_data + "media/" + nb + (dev.empty() ? "_mic.wav" : "_ko2.wav");
    g_picFor = -1;
    if (PcMicStart(dev, path)) g_micState = 1;
    else Toast(dev.empty() ? "No microphone found" : "No KO II sound input: is it plugged in with USB?", 5);
}
static void StartMic() { PcMicBegin(""); }
static void StartKoMic() { PcMicBegin("EP-133"); }
static void StopMic() { PcMicStop(); }
static void SaveVideoAs(const std::string& p) {
    std::string out;
    if (plat::SaveFileDialog("Save the video", "pinguus_pocket.mp4", out)) {
        std::string d; if (ReadAllFile(p, d) && WriteAllFile(out, d)) Toast("Saved: " + out); else Toast("Could not save there");
    }
}
static void SaveToGallery(const std::string& p) { plat::Reveal(p); }
static void ShareVideo(const std::string& p) { plat::Reveal(p); }
static void Vibrate(int) {}
// the PC: the webcam (media_win.cpp) and GRAB of another window (grab_win.cpp)
void PcCamStart(int which);
void PcCamStop();
struct PcWindow { void* hwnd; std::string title; };
std::vector<PcWindow> PcListWindows();
bool PcGrabStart(void* hwnd, const std::string& path);
void PcGrabStop();
int PcGrabState();
std::string PcGrabTake();
static bool g_grabPick = false;              // the list of windows to grab
static std::vector<PcWindow> g_grabWins;
static void StartCamera(bool front) { if (!g_test.on) PcCamStart(front ? 1 : 0); }   // the self test sends made-up pictures instead
static void StopCamera() { PcCamStop(); }
static void GrabApp() { g_grabWins = PcListWindows(); g_grabPick = true; }
static void StopGrab() { PcGrabStop(); }
static void FindBtMidi() { Toast("Bluetooth MIDI is on the phone"); }
// MIDI on Windows: midi_pc.cpp (winmm)
bool PcMidiSend(const uint8_t* d, int n);
void PcMidiStart();
void PcMidiPoll();
std::string PcMidiName();
std::string PcMidiList();
void PcMidiStop();
static bool g_fakeKo = false;   // self test: a made-up KO II answers (FakeKoSend, further down)
static bool FakeKoSend(const uint8_t* d, int n);
static bool MidiSend(const uint8_t* d, int n) { return g_fakeKo ? FakeKoSend(d, n) : PcMidiSend(d, n); }
static std::string MidiOutName() { return g_fakeKo ? std::string("EP-133 (made up for the test)") : PcMidiName(); }
static void MidiIoStart() { PcMidiStart(); }
static void MidiIoPoll() { PcMidiPoll(); }
static void SensorsEnable(bool) {}
#endif

// ---------------------------------------------------------------- the audio engine
static Engine g_eng;
static std::mutex g_takeM;
static bool g_take = false;              // LIVE TAKE: what you play (picture + sound) goes into a video
static std::vector<float> g_takeBuf;
static void AudioCB(void* buf, unsigned int frames) {
    g_eng.render((float*)buf, (int)frames);
    // the song position for the MIDI clock (this thread writes the engine: no lock needed to read it here)
    g_songSamples = g_eng.pass * g_eng.loopLen() + g_eng.pos; g_songStamp = HostTime(); g_songPlaying = g_eng.playing; g_songBpm = g_eng.bpm;
    if (g_take) { std::lock_guard<std::mutex> l(g_takeM); const float* f = (const float*)buf; g_takeBuf.insert(g_takeBuf.end(), f, f + frames * 2); }
}

// ---------------------------------------------------------------- pads
static Color kPadColors[NPAD];   // a hue per key, each group its own shade
static void InitPadColors() {
    const float sat[4] = { 0.62f, 0.5f, 0.68f, 0.45f }, val[4] = { 0.95f, 0.9f, 0.85f, 1.0f };
    for (int i = 0; i < NPAD; i++) { int g = i / 12, k = i % 12; kPadColors[i] = ColorFromHSV(std::fmod(k * 30.0f + g * 12.0f, 360.0f), sat[g], val[g]); }
}
static const int VFPS = 16, VW = 256;   // pad pictures: small enough for 48 pads in a phone's memory

struct Pad {
    std::string path, name;
    bool used = false, loading = false;
    MediaInfo mi;
    std::shared_ptr<AudioBuf> full;     // up to 30 s of its sound
    double in = 0, out = 1;
    int root = 60; float cents = 0; int tune = 0; bool inTune = true;
    PadSound snd;                       // sound settings (the audio buffers are filled by PushPad)
    PadLook look;
    // picture of the trimmed part
    std::vector<uint8_t> frames; int fw = 0, fh = 0, fn = 0; double vfps = VFPS; bool still = false, gif = false;
    std::vector<uint8_t> alpha;         // transparency of the frames (PNG / GIF), empty = solid
    Texture2D tex{}; int texFrame = -1;
    // the whole clip, small, while the editor is open (to see where to cut)
    std::vector<uint8_t> scrub; int sw = 0, sh = 0, sn = 0; double sfps = 8; bool scrubLoading = false;
    Texture2D scrubTex{}; int scrubFrame = -1;
    int version = 0;
    std::string pic;                    // a picture of its own (image, GIF or video) instead of the clip's
    int picVersion = 0; bool placeBox = false;
    bool cam = false;                   // LIVE CAMERA pad: its picture is the phone's camera, now
};
static Pad g_pad[NPAD];
static int g_order[NPAD];   // drawing order in the video: the last one is on top

struct LoadResult {
    int pad = 0, version = 0; int kind = 0;   // 0 whole load, 1 frames of the trim, 2 scrub frames, 3 the pad's own picture
    std::string path; MediaInfo mi;
    std::shared_ptr<AudioBuf> full; double in = 0, out = 1; int root = 60; float cents = 0;
    std::vector<uint8_t> frames; int fw = 0, fh = 0, fn = 0; double vfps = VFPS; bool still = false, gif = false;
    std::vector<uint8_t> alpha;   // PNG / GIF with transparency: one byte a pixel (empty = solid)
    bool ok = false; std::string err;
};
static std::mutex g_resM;
static std::deque<LoadResult> g_results;
static std::atomic<int> g_jobs{ 0 };

// One loader thread: clips load one after another (less memory at once)
static std::mutex g_jobM;
static std::condition_variable g_jobCv;
static std::deque<std::function<void()>> g_jobQ;
static void RunJob(std::function<void()> f) {
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            for (;;) {
                std::function<void()> f;
                { std::unique_lock<std::mutex> l(g_jobM); g_jobCv.wait(l, [] { return !g_jobQ.empty(); }); f = std::move(g_jobQ.front()); g_jobQ.pop_front(); }
                f();
            }
        }).detach();
    });
    { std::lock_guard<std::mutex> l(g_jobM); g_jobQ.push_back(std::move(f)); }
    g_jobCv.notify_one();
}
static void PostResult(LoadResult&& r) { std::lock_guard<std::mutex> l(g_resM); g_results.push_back(std::move(r)); }

static std::shared_ptr<AudioBuf> Slice(const AudioBuf& a, double t0, double t1) {
    auto b = std::make_shared<AudioBuf>();
    int64_t s = std::clamp<int64_t>((int64_t)(t0 * PSR), 0, a.frames), e = std::clamp<int64_t>((int64_t)(t1 * PSR), s, a.frames);
    b->frames = e - s;
    b->d.assign((size_t)b->frames * 2 + 4, 0.0f);
    if (b->frames) memcpy(b->d.data(), &a.d[s * 2], (size_t)b->frames * 8);
    int fade = (int)std::min<int64_t>(220, b->frames / 4);
    for (int i = 0; i < fade; i++) { float g = (float)i / fade; int64_t j = b->frames - 1 - i; b->d[j * 2] *= g; b->d[j * 2 + 1] *= g; b->d[i * 2] *= g; b->d[i * 2 + 1] *= g; }
    return b;
}
static std::shared_ptr<AudioBuf> ReversedBuf(const AudioBuf& a) {
    auto r = std::make_shared<AudioBuf>();
    r->frames = a.frames; r->d.assign(a.d.size(), 0.0f);
    for (int64_t i = 0; i < a.frames; i++) { r->d[i * 2] = a.d[(a.frames - 1 - i) * 2]; r->d[i * 2 + 1] = a.d[(a.frames - 1 - i) * 2 + 1]; }
    return r;
}

// GIFs frame by frame (a big GIF loaded whole can take hundreds of MB): each
// frame is shrunk as soon as it is decoded. At most 120 frames.
static bool LoadGif(const std::string& data, LoadResult& r) {
    stbi__context s;
    stbi__start_mem(&s, (const stbi_uc*)data.data(), (int)data.size());
    if (!stbi__gif_test(&s)) return false;
    stbi__gif g;
    memset(&g, 0, sizeof(g));
    std::vector<uint8_t> prev1, prev2;
    double delays = 0;
    int comp = 0, w = 0, h = 0, n = 0;
    std::vector<uint8_t> out;
    for (;;) {
        stbi_uc* u = stbi__gif_load_next(&s, &g, &comp, 4, prev2.empty() ? nullptr : prev2.data());
        if (!u || u == (stbi_uc*)&s) break;
        size_t stride = (size_t)g.w * g.h * 4;
        prev2.swap(prev1); prev1.assign(u, u + stride);
        if (!w) { w = std::max(2, std::min(VW, g.w) & ~1); h = std::max(2, (int)(w * (double)g.h / g.w) & ~1); }
        out.resize((size_t)(n + 1) * w * h * 4);
        uint8_t* d = &out[(size_t)n * w * h * 4];
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const stbi_uc* p = u + ((size_t)(y * g.h / h) * g.w + x * g.w / w) * 4;
            d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = p[3]; d += 4;
        }
        delays += g.delay > 0 ? g.delay : 100;
        if (++n >= 120) break;
    }
    STBI_FREE(g.out); STBI_FREE(g.history); STBI_FREE(g.background);
    if (n == 0) return false;
    // RGB + its transparency (kept apart: the rest of the app works with RGB)
    r.frames.resize((size_t)n * w * h * 3);
    bool clear = false;
    for (size_t i = 0; i < (size_t)n * w * h; i++) { for (int c = 0; c < 3; c++) r.frames[i * 3 + c] = out[i * 4 + c]; clear |= out[i * 4 + 3] < 250; }
    if (clear) { r.alpha.resize((size_t)n * w * h); for (size_t i = 0; i < r.alpha.size(); i++) r.alpha[i] = out[i * 4 + 3]; }
    r.fw = w; r.fh = h; r.fn = n; r.still = n == 1; r.gif = true;
    r.vfps = std::clamp(1000.0 / (delays / n), 4.0, 50.0);
    r.mi.hasV = true; r.mi.w = w; r.mi.h = h; r.mi.dur = n / r.vfps;
    return true;
}
static bool LoadPicture(const std::string& path, LoadResult& r) {
    std::string data;
    if (!ReadAllFile(path, data)) return false;
    std::string ext = ExtLower(path);
    if (ext == ".gif") return LoadGif(data, r);
    Image img = LoadImageFromMemory(ext.c_str(), (const unsigned char*)data.data(), (int)data.size());
    if (!img.data) return false;
    int w = std::max(2, std::min(VW, img.width) & ~1), h = std::max(2, (int)(w * (double)img.height / img.width) & ~1);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    ImageResize(&img, w, h);
    {
        const uint8_t* d = (const uint8_t*)img.data;
        r.frames.resize((size_t)w * h * 3);
        bool clear = false;
        for (size_t i = 0; i < (size_t)w * h; i++) { r.frames[i * 3] = d[i * 4]; r.frames[i * 3 + 1] = d[i * 4 + 1]; r.frames[i * 3 + 2] = d[i * 4 + 2]; clear |= d[i * 4 + 3] < 250; }
        if (clear) { r.alpha.resize((size_t)w * h); for (size_t i = 0; i < r.alpha.size(); i++) r.alpha[i] = d[i * 4 + 3]; }
    }
    UnloadImage(img);
    r.fw = w; r.fh = h; r.fn = 1; r.still = true;
    r.mi.hasV = true; r.mi.w = w; r.mi.h = h; r.mi.dur = 1;
    return true;
}
static bool IsPicture(const std::string& p) { std::string e = ExtLower(p); return e == ".png" || e == ".jpg" || e == ".jpeg" || e == ".gif" || e == ".bmp"; }

// the sound of a new clip: where it starts (after its silence), 1.5 s, its note
static void AnalyseSound(LoadResult& r, std::vector<float>&& a) {
    r.full = std::make_shared<AudioBuf>();
    r.full->frames = (int64_t)a.size() / 2;
    r.full->d = std::move(a); r.full->d.resize((size_t)r.full->frames * 2 + 4, 0.0f);
    r.in = std::min(LeadingSilence(*r.full), std::max(0.0, r.full->frames / (double)PSR - 0.1));
    r.out = std::min(r.full->frames / (double)PSR, r.in + 1.5);
    auto s = Slice(*r.full, r.in, r.out);
    double f = 0; int n = DetectPitch(*s, &f);
    if (n >= 12 && n <= 108 && f > 0) { r.root = n; r.cents = (float)(1200 * std::log2(f / (440 * std::pow(2.0, (n - 69) / 12.0)))); }
}
#if defined(PLATFORM_WEB)
// The browser decodes (pocket.js: decodeAudioData + a <video> seeked frame by
// frame) and calls pp_media back; a whole load asks first for the sound, then
// for the pictures of the cut.
struct WebJob { LoadResult r; int stage = 0; };   // 0 sound of a whole load, 1 pictures
static std::map<int, WebJob> g_web;
static int g_webId = 0;
EM_JS(void, js_media, (int id, const char* path, int wantAudio, double maxSec, int wantFrames, double t0, double t1, int outW, int fps),
      { Module.PP.media(id, UTF8ToString(path), wantAudio, maxSec, wantFrames, t0, t1, outW, fps); });
static void WebMedia(LoadResult&& r, int stage, bool audio, bool frames, double t0, double t1, int outW, int fps) {
    int id = ++g_webId;
    std::string path = r.path;
    g_web[id] = WebJob{ std::move(r), stage };
    js_media(id, path.c_str(), audio, 30, frames, t0, t1, outW, fps);
}
extern "C" EMSCRIPTEN_KEEPALIVE void pp_media(int id, int ok, int hasV, int hasA, int w, int h, double dur,
                                              const float* audio, int aframes, const uint8_t* rgb, int fw, int fh, int fn, double vfps) {
    auto it = g_web.find(id);
    if (it == g_web.end()) return;
    WebJob j = std::move(it->second); g_web.erase(it);
    LoadResult& r = j.r;
    if (j.stage == 0) {
        r.ok = ok != 0; r.mi.hasV = hasV; r.mi.hasA = hasA; r.mi.w = w; r.mi.h = h; r.mi.dur = dur;
        if (r.ok && audio && aframes > 0) AnalyseSound(r, std::vector<float>(audio, audio + (size_t)aframes * 2));
        else { r.mi.hasA = false; r.in = 0; r.out = std::min(2.0, std::max(0.2, dur)); }
        if (r.ok && hasV) { double a = r.in, b = std::min(r.out, r.in + 3.0); WebMedia(std::move(r), 1, false, true, a, b, VW, VFPS); return; }
        if (!r.ok) r.err = "could not read it";
        PostResult(std::move(r)); g_jobs--;
        return;
    }
    if (rgb && fn > 0) { r.frames.assign(rgb, rgb + (size_t)fw * fh * 3 * fn); r.fw = fw; r.fh = fh; r.fn = fn; if (vfps > 0) r.vfps = vfps; }
    if (r.kind != 0) r.ok = ok && fn > 0;   // a whole load is fine with its sound alone
    if (!r.ok && r.err.empty()) r.err = r.kind == 3 ? "no picture in it" : "could not read it";
    PostResult(std::move(r)); g_jobs--;
}
#endif
static void StartLoad(int pad, const std::string& path) {
    Pad& p = g_pad[pad];
    p.loading = true; p.used = true; p.path = path; p.name = BaseNameOf(path);
    int ver = ++p.version;
    g_jobs++;
#if defined(PLATFORM_WEB)
    {
        LoadResult r; r.pad = pad; r.version = ver; r.path = path;
        if (IsPicture(path)) { r.ok = LoadPicture(path, r); if (!r.ok) r.err = "could not read it"; PostResult(std::move(r)); g_jobs--; return; }
        WebMedia(std::move(r), 0, true, false, 0, 0, 0, 0);
        return;
    }
#endif
    RunJob([pad, path, ver] {
        LoadResult r; r.pad = pad; r.version = ver; r.path = path;
        if (IsPicture(path)) r.ok = LoadPicture(path, r);
        else if (MediaProbe(path, r.mi)) {
            r.ok = true;
            if (r.mi.hasA) {
                std::vector<float> a;
                if (MediaAudio(path, 30, a)) AnalyseSound(r, std::move(a));
            } else { r.in = 0; r.out = std::min(2.0, std::max(0.2, r.mi.dur)); }
            if (r.mi.hasV) MediaFrames(path, r.in, std::min(r.out, r.in + 3.0), VW, VFPS, r.frames, r.fw, r.fh, r.fn);
        }
        if (!r.ok) r.err = "could not read it";
        PostResult(std::move(r));
        g_jobs--;
    });
}
// The pad's own picture: an image, a GIF, or the first 3 s of a video. It starts on every hit.
static void StartPicture(int pad, const std::string& path, bool own = true) {
    Pad& p = g_pad[pad];
    if (own) p.pic = path;
    int ver = ++p.picVersion;
    g_jobs++;
#if defined(PLATFORM_WEB)
    {
        LoadResult r; r.pad = pad; r.version = ver; r.kind = 3; r.path = path;
        if (IsPicture(path)) { r.ok = LoadPicture(path, r); if (!r.ok) r.err = "no picture in it"; PostResult(std::move(r)); g_jobs--; return; }
        WebMedia(std::move(r), 1, false, true, 0, 3, VW, VFPS);
        return;
    }
#endif
    RunJob([pad, path, ver] {
        LoadResult r; r.pad = pad; r.version = ver; r.kind = 3; r.path = path;
        if (IsPicture(path)) r.ok = LoadPicture(path, r);
        else { MediaInfo mi; if (MediaProbe(path, mi) && mi.hasV) r.ok = MediaFrames(path, 0, std::min(3.0, std::max(0.1, mi.dur)), VW, VFPS, r.frames, r.fw, r.fh, r.fn) && r.fn > 0; }
        if (!r.ok) r.err = "no picture in it";
        PostResult(std::move(r));
        g_jobs--;
    });
}
static void ReloadFrames(int pad);
static void ClearPicture(int pad) {   // back to the clip's own picture (or none for a sound)
    Pad& p = g_pad[pad];
    p.pic.clear(); p.picVersion++;
    p.frames.clear(); p.fn = 0; p.still = p.gif = false; p.texFrame = -1;
    if (p.mi.hasV) { if (IsPicture(p.path)) StartPicture(pad, p.path, false); else ReloadFrames(pad); }
}
static void ReloadFrames(int pad) {
    Pad& p = g_pad[pad];
    if (!p.mi.hasV || IsPicture(p.path) || !p.pic.empty()) return;
    int ver = ++p.version;
    std::string path = p.path; double a = p.in, b = std::min(p.out, p.in + 3.0);
    g_jobs++;
#if defined(PLATFORM_WEB)
    { LoadResult r; r.pad = pad; r.version = ver; r.kind = 1; r.path = path; WebMedia(std::move(r), 1, false, true, a, b, VW, VFPS); return; }
#endif
    RunJob([pad, path, ver, a, b] {
        LoadResult r; r.pad = pad; r.version = ver; r.kind = 1;
        r.ok = MediaFrames(path, a, b, VW, VFPS, r.frames, r.fw, r.fh, r.fn);
        PostResult(std::move(r));
        g_jobs--;
    });
}
static void LoadScrub(int pad) {
    Pad& p = g_pad[pad];
    if (!p.mi.hasV || IsPicture(p.path) || p.scrubLoading || p.sn > 0) return;
    p.scrubLoading = true;
    std::string path = p.path; double dur = std::min(30.0, std::max(0.1, p.full ? p.full->frames / (double)PSR : p.mi.dur));
    int ver = p.version;
    g_jobs++;
#if defined(PLATFORM_WEB)
    { LoadResult r; r.pad = pad; r.version = ver; r.kind = 2; r.path = path; WebMedia(std::move(r), 1, false, true, 0, dur, 240, 6); return; }
#endif
    RunJob([pad, path, dur, ver] {
        LoadResult r; r.pad = pad; r.version = ver; r.kind = 2;
        r.ok = MediaFrames(path, 0, dur, 240, 6, r.frames, r.fw, r.fh, r.fn);
        r.vfps = 6;
        PostResult(std::move(r));
        g_jobs--;
    });
}

static double PadRate(const Pad& p) { return std::pow(2.0, (p.tune - (p.inTune ? p.cents / 100.0 : 0)) / 12.0); }
// Gives the engine this pad's sound and settings as they are now
static void PushPad(int i) {
    Pad& p = g_pad[i];
    std::shared_ptr<AudioBuf> s = (p.used && p.full) ? Slice(*p.full, p.in, p.out) : nullptr;
    std::shared_ptr<AudioBuf> rv = s ? ReversedBuf(*s) : nullptr;
    std::shared_ptr<AudioBuf> fit;
    if (s && p.snd.loopFit && p.snd.loopLen > 0) {
        double bpm, beats; { std::lock_guard<std::mutex> l(g_eng.m); bpm = g_eng.bpm; beats = g_eng.beats; }
        double bar = 60.0 / bpm * beats, mult[5] = { 0, 0.5, 1, 2, 4 };
        double outSec = bar * mult[std::clamp(p.snd.loopLen, 0, 4)] * PadRate(p);   // played at the pad's rate: lasts exactly the loop
        fit = PitchStretch(p.snd.reverse ? *rv : *s, 0, 0, outSec);
    }
    std::lock_guard<std::mutex> l(g_eng.m);
    PadSound ps = p.snd;
    ps.a = s; ps.rev = rv; ps.fit = fit; ps.rate = PadRate(p);
    g_eng.pad[i] = ps;
    if (p.snd.lpHz < 19000) g_eng.lp[i].set(0, p.snd.lpHz); else g_eng.lp[i].on = false;
    if (p.snd.hpHz > 25) g_eng.hp[i].set(1, p.snd.hpHz); else g_eng.hp[i].on = false;
}
static int g_camPad = -1;
static bool g_camFront = false;
static void AddCameraPad(int target, bool fromProject);
static void AutoChop(int src);
static void ChopToGroup(int src, int g, bool toKo);
static int g_pasteFrom = -1;   // COPY PAD: the pad being pasted (tap pads to paste it)
static void PastePad(int src, int d);
static bool Ko2Present();   // the EP-133 K.O. II part is further down
static void Ko2SendPads(const std::vector<int>& pads, bool assign = true);
static void Ko2Undo();
static void Ko2ReadDone();
struct SavedPad { bool has = false; double in = -1, out = -1; int tune = 0; bool inTune = true; };
static SavedPad g_saved[48];
static bool Ko2HasUndo();
static bool Ko2Busy();
static bool Ko2Armed(int pad);
static void Ko2Arm(int pad);
static void ClearPad(int i) {
    Pad& p = g_pad[i];
    if (p.cam) { StopCamera(); if (g_camPad == i) g_camPad = -1; }
    if (p.tex.id) UnloadTexture(p.tex);
    if (p.scrubTex.id) UnloadTexture(p.scrubTex);
    int v = p.version;
    p = Pad();
    p.version = v + 1;
    PushPad(i);
}

// ---------------------------------------------------------------- project
static int g_view = 0;     // 0 the boxes (layout), 1 the last pad full screen
static int g_format = 0;   // 0 16:9, 1 9:16, 2 1:1
static int g_layout = 0;   // last template used
static bool g_playMode = false;      // PLAY: the pads are only for playing (no edit / loop corners, no long press)
static bool g_layoutCustom = false;   // boxes moved by hand: new clips do not rearrange them
static bool g_scenes = false;          // every pattern has its own boxes (the picture changes with the song)
static Box01 g_scene[NPAT][NPAD];
static Box01& BoxRef(int pad, int pat) { return g_scenes ? g_scene[std::clamp(pat, 0, NPAT - 1)][pad] : g_pad[pad].look.box; }
static int CurPattern() { std::lock_guard<std::mutex> l(g_eng.m); return g_eng.cur; }
static std::vector<std::vector<Hit>> g_undo;

template <class F> static void VisitLook(PadLook& L, F&& f) {
    f.b("flipAlt", L.flipAlt); f.b("zoomPunch", L.zoomPunch); f.b("flash", L.flash); f.b("shake", L.shake); f.b("bounce", L.bounce); f.b("squash", L.squash);
    f.b("spin", L.spin); f.b("slideIn", L.slideIn); f.b("invertAlt", L.invertAlt); f.b("strobe", L.strobe); f.b("rgbHit", L.rgbHit); f.b("hueByPitch", L.hueByPitch);
    f.b("glitchHit", L.glitchHit); f.b("fade", L.fade); f.b("gray", L.gray); f.b("invert", L.invert); f.b("chroma", L.chroma); f.b("spill", L.spill);
    f.f("bright", L.bright); f.f("contrast", L.contrast); f.f("sat", L.sat); f.f("hue", L.hue); f.f("posterize", L.posterize);
    f.f("blur", L.blur); f.f("pixelate", L.pixelate); f.f("rgbSplit", L.rgbSplit); f.f("wave", L.wave); f.f("rotate", L.rotate); f.f("zoom", L.zoom);
    f.f("opacity", L.opacity); f.f("keyTol", L.keyTol); f.f("keySoft", L.keySoft); f.f("lumaTol", L.lumaTol);
    f.f("sides", L.sides); f.f("shapeSize", L.shapeSize); f.f("round", L.round); f.f("outline", L.outline); f.f("spinShape", L.spinShape);
    f.f("bx", L.box.x); f.f("by", L.box.y); f.f("bw", L.box.w); f.f("bh", L.box.h);
    f.i("fit", L.fit); f.i("idle", L.idle); f.i("vidSpeed", L.vidSpeed); f.i("mirror", L.mirror); f.i("lumaKey", L.lumaKey); f.i("shape", L.shape);
    f.c("keyColor", L.keyColor);
}
template <class F> static void VisitSound(PadSound& S, F&& f) {
    f.f("gain", S.gain); f.f("pan", S.pan); f.b("cut", S.cut); f.b("reverse", S.reverse); f.b("loop", S.loop); f.i("mode", S.mode);
    f.f("attack", S.attackMs); f.f("release", S.releaseMs); f.f("lp", S.lpHz); f.f("hp", S.hpHz); f.i("stutter", S.stutter);
    f.f("crush", S.crush); f.f("echo", S.echo); f.i("echoTime", S.echoTime); f.f("room", S.room);
    f.i("loopLen", S.loopLen); f.b("loopFit", S.loopFit); f.b("mute", S.mute); f.b("solo", S.solo);
    f.f("grainMs", S.grainMs); f.f("grainDens", S.grainDens); f.f("grainSpray", S.grainSpray); f.f("grainPitch", S.grainPitch); f.f("grainRev", S.grainRev);
    f.f("shuffle", S.shuffle); f.i("shuffleDiv", S.shuffleDiv); f.f("tapeStop", S.tapeStop); f.f("wobble", S.wobble);
    f.f("ring", S.ring); f.f("dropout", S.dropout); f.f("skip", S.skip);
}
struct JsonWriter {
    Json& j;
    void b(const char* k, bool& v) { j.set(k, v); }
    void f(const char* k, float& v) { j.set(k, v); }
    void i(const char* k, int& v) { j.set(k, v); }
    void c(const char* k, Color& v) { Json a = Json::array(); a.push((int)v.r); a.push((int)v.g); a.push((int)v.b); j.set(k, a); }
};
struct JsonReader {
    const Json& j;
    void b(const char* k, bool& v) { v = j.boolean(k, v); }
    void f(const char* k, float& v) { v = (float)j.num(k, v); }
    void i(const char* k, int& v) { v = j.inum(k, v); }
    void c(const char* k, Color& v) { const Json& a = j[k]; if (a.size() >= 3) v = { (unsigned char)a.a[0].n, (unsigned char)a.a[1].n, (unsigned char)a.a[2].n, 255 }; }
};

static void SaveProject() {
    Json j = Json::object();
    { std::lock_guard<std::mutex> l(g_eng.m);
      j.set("bpm", g_eng.bpm); j.set("quant", g_eng.quant); j.set("metro", g_eng.metro); j.set("cur", g_eng.cur); j.set("songMode", g_eng.songMode);
      Json& ch = j.set("chain", Json::array()); for (int c : g_eng.chain) ch.push(c);
      Json& pats = j.set("patterns", Json::array());
      for (int p = 0; p < NPAT; p++) {
          Json x = Json::object(); x.set("bars", g_eng.bars[p]);
          double L = (double)g_eng.loopLenOf(p);
          Json& s = x.set("hits", Json::array());
          for (auto& h : g_eng.pat[p]) { Json a = Json::array(); a.push(h.pos / L); a.push(h.pad); a.push(h.vel); a.push(h.len / L); a.push(h.loop ? 1 : 0); s.push(a); }
          pats.push(x);
      } }
    j.set("view", g_view); j.set("format", g_format); j.set("layout", g_layout); j.set("layoutCustom", g_layoutCustom); j.set("playMode", g_playMode);
    { Json& ph = j.set("phone", Json::object()); ph.set("force", g_phone.force); ph.set("tilt", g_phone.tilt); ph.set("shake", g_phone.shake); ph.set("vibrate", g_phone.vibrate); ph.set("camFront", g_camFront); }
    { Json& rk = j.set("rack", Json::object()); VisitRack(g_rackUser, JsonWriter{ rk }); }
    { Json& md = j.set("midi", Json::object()); md.set("clock", g_clockMode); md.set("koSound", g_koSound); md.set("group", g_group); md.set("koFollow", g_koFollow); md.set("groupVideo", g_groupVideo); { Json& lg = md.set("layoutG", Json::array()); for (int g = 0; g < 4; g++) lg.push(g_layoutG[g]); } md.set("koLeadGroup", g_koLeadGroup); md.set("koWithFx", g_koWithFx); Json& nm = md.set("noteMap48", Json::array()); for (int n = 0; n < 128; n++) nm.push(g_noteMap[n]); }
    j.set("scenes", g_scenes);
    { Json& sc = j.set("sceneBoxes", Json::array()); for (auto& pt : g_scene) for (auto& bx : pt) { Json a = Json::array(); a.push(bx.x); a.push(bx.y); a.push(bx.w); a.push(bx.h); sc.push(a); } }
    { Json& o = j.set("order", Json::array()); for (int i = 0; i < NPAD; i++) o.push(g_order[i]); }
    j.set("lookV", 2);   // 2: LAYERS top = front, "between hits" HIDDEN by default
    Json& ps = j.set("pads", Json::array());
    for (int i = 0; i < NPAD; i++) {
        Pad& p = g_pad[i];
        Json x = Json::object();
        if (p.used) {
            x.set("path", p.path); if (!p.pic.empty()) x.set("pic", p.pic); x.set("in", p.in); x.set("out", p.out); x.set("tune", p.tune); x.set("inTune", p.inTune); x.set("root", p.root); x.set("cents", p.cents);
            Json& lk = x.set("look", Json::object()); VisitLook(p.look, JsonWriter{ lk });
            Json& sd = x.set("sound", Json::object()); VisitSound(p.snd, JsonWriter{ sd });
        }
        ps.push(x);
    }
    std::string out; j.dump(out);
    WriteAllFile(g_data + "project.json", out);
    extern std::string g_projName;
    if (!g_projName.empty()) {   // and its named copy (OPEN lists them)
        std::error_code ec; std::filesystem::create_directories(g_data + "projects", ec);
        WriteAllFile(g_data + "projects/" + g_projName + ".json", out);
        WriteAllFile(g_data + "current.txt", g_projName);
    }
#if defined(PLATFORM_WEB)
    SyncFiles();
#endif
}
static void LoadProject() {
    std::string d;
    if (!ReadAllFile(g_data + "project.json", d)) return;
    bool ok = false; Json j = Json::parse(d, &ok);
    if (!ok) return;
    { std::lock_guard<std::mutex> l(g_eng.m);
      g_eng.bpm = j.num("bpm", 120); g_eng.quant = j.inum("quant", 4); g_eng.metro = j.boolean("metro", true);
      g_eng.cur = std::clamp(j.inum("cur"), 0, NPAT - 1); g_eng.songMode = j.boolean("songMode");
      for (auto& c : j["chain"].a) g_eng.chain.push_back(std::clamp((int)c.n, 0, NPAT - 1));
      auto& pats = j["patterns"].a;
      for (int p = 0; p < NPAT && p < (int)pats.size(); p++) {
          g_eng.bars[p] = std::clamp(pats[p].inum("bars", 2), 1, 8);
          double L = (double)g_eng.loopLenOf(p);
          for (auto& a : pats[p]["hits"].a) if (a.a.size() >= 3) {
              Hit h; h.pos = (int64_t)(a.a[0].n * L); h.pad = (int)a.a[1].n; h.vel = (float)a.a[2].n; h.len = a.a.size() >= 4 ? (int64_t)(a.a[3].n * L) : 0; h.skipPass = NOSKIP; h.loop = a.a.size() >= 5 && a.a[4].n > 0.5;
              if (h.pad >= 0 && h.pad < NPAD) g_eng.pat[p].push_back(h);
          }
      } }
    g_view = j.inum("view"); g_format = j.inum("format"); g_layout = j.inum("layout"); g_layoutCustom = j.boolean("layoutCustom"); g_playMode = j.boolean("playMode");
    { auto& ph = j["phone"]; g_phone.force = ph.boolean("force", true); g_phone.tilt = ph.boolean("tilt"); g_phone.shake = ph.boolean("shake"); g_phone.vibrate = ph.boolean("vibrate", true); g_camFront = ph.boolean("camFront"); }
    VisitRack(g_rackUser, JsonReader{ j["rack"] });
    { auto& md = j["midi"]; g_clockMode = std::clamp(md.inum("clock"), 0, 2); g_koSound = md.boolean("koSound"); g_group = std::clamp(md.inum("group"), 0, NGROUP - 1); g_koFollow = md.boolean("koFollow", true); g_groupVideo = md.boolean("groupVideo", false); { auto& lg = md["layoutG"].a; for (int g = 0; g < 4 && g < (int)lg.size(); g++) g_layoutG[g] = std::clamp((int)lg[g].n, 0, kLayouts - 1); } g_koLeadGroup = md.boolean("koLeadGroup"); g_koWithFx = md.boolean("koWithFx"); auto& nm = md["noteMap48"].a; if (nm.size() == 128) for (int n = 0; n < 128; n++) g_noteMap[n] = std::clamp((int)nm[n].n, -2, NPAD - 1); }
    g_scenes = j.boolean("scenes");
    { auto& sc = j["sceneBoxes"].a; for (size_t k = 0; k < sc.size() && k < (size_t)NPAT * NPAD; k++) if (sc[k].a.size() >= 4) g_scene[k / NPAD][k % NPAD] = { (float)sc[k].a[0].n, (float)sc[k].a[1].n, (float)sc[k].a[2].n, (float)sc[k].a[3].n }; }
    { auto& o = j["order"].a; if ((int)o.size() == NPAD) for (int i = 0; i < NPAD; i++) g_order[i] = std::clamp((int)o[i].n, 0, NPAD - 1); }
    bool oldLooks = j.inum("lookV") < 2;
    if (oldLooks) { bool plain = true; for (int i = 0; i < NPAD; i++) plain &= g_order[i] == i; if (plain) for (int i = 0; i < NPAD; i++) g_order[i] = NPAD - 1 - i; }   // never moved: pad 1 in front
    auto& ps = j["pads"].a;
    for (int i = 0; i < NPAD && i < (int)ps.size(); i++) {
        std::string path = ps[i].str("path");
        if (path.empty()) continue;
        if (path == "camera:") {   // the live camera pad
            VisitLook(g_pad[i].look, JsonReader{ ps[i]["look"] });
            VisitSound(g_pad[i].snd, JsonReader{ ps[i]["sound"] });
            g_saved[i].has = false;
            g_pad[i].used = true; g_pad[i].path = path; g_pad[i].name = "CAMERA"; g_pad[i].cam = true; g_camPad = i;
            continue;
        }
        std::ifstream test(path, std::ios::binary);
        if (!test) continue;
        g_saved[i] = { true, ps[i].num("in", -1), ps[i].num("out", -1), ps[i].inum("tune"), ps[i].boolean("inTune", true) };
        VisitLook(g_pad[i].look, JsonReader{ ps[i]["look"] });
        if (oldLooks && g_pad[i].look.idle == 1) g_pad[i].look.idle = 2;   // faded between hits -> hidden (shown faded while editing)
        VisitSound(g_pad[i].snd, JsonReader{ ps[i]["sound"] });
        StartLoad(i, path);
        std::string pic = ps[i].str("pic");
        if (!pic.empty() && std::ifstream(pic, std::ios::binary)) StartPicture(i, pic);
    }
}
static double g_saveAt = 0;
static void Dirty() { g_saveAt = GetTime() + 1.0; }
// ---- projects: each one is projects/<name>.json; project.json is the one open now
std::string g_projName;
static std::string SafeName(const std::string& n) {
    std::string o;
    for (char c : n) if (o.size() < 24 && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_')) o += c;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    while (!o.empty() && o.front() == ' ') o.erase(o.begin());
    return o;
}
static std::vector<std::string> ListProjects() {
    std::vector<std::string> v;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(g_data + "projects", ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        std::string f = it->path().filename().string();
        if (f.size() > 5 && f.substr(f.size() - 5) == ".json") v.push_back(f.substr(0, f.size() - 5));
    }
    std::sort(v.begin(), v.end());
    return v;
}
static void InitProjectName() {   // the first time: the project there is "My project"
    std::string n;
    if (ReadAllFile(g_data + "current.txt", n)) n = SafeName(n);
    g_projName = n.empty() ? "My project" : n;
}
static void ResetProject() {   // an empty project (the pads, the song, the settings)
    for (int i = 0; i < NPAD; i++) { ClearPad(i); g_saved[i] = SavedPad(); g_order[i] = NPAD - 1 - i; }
    { std::lock_guard<std::mutex> l(g_eng.m);
      g_eng.playing = false; g_eng.recording = false; g_eng.pos = 0; g_eng.pass = 0;
      for (int p = 0; p < NPAT; p++) { g_eng.pat[p].clear(); g_eng.bars[p] = 2; }
      g_eng.chain.clear(); g_eng.cur = 0; g_eng.queued = -1; g_eng.songMode = false; g_eng.bpm = 120; g_eng.quant = 4; g_eng.metro = true;
      for (int i = 0; i < NPAD; i++) { g_eng.latched[i] = false; g_eng.looping[i] = false; } }
    g_undo.clear();
    g_view = 0; g_format = 0; g_layout = 0; g_layoutCustom = false; g_playMode = false; g_scenes = false;
    for (auto& pt : g_scene) for (auto& b : pt) b = Box01();
    g_rackUser = RackSettings();
    DefaultNoteMap(); g_group = 0; g_koSound = false; g_clockMode = 0; g_koFollow = true; g_koLeadGroup = false; g_koWithFx = false; g_groupVideo = true; for (int& x : g_layoutG) x = 0;
}
static std::string NextProjectName() {
    auto v = ListProjects();
    for (int k = 1; ; k++) { std::string n = "Project " + std::to_string(k); if (std::find(v.begin(), v.end(), n) == v.end() && n != g_projName) return n; }
}
static void NewProject() {
    SaveProject();
    ResetProject();
    g_projName = NextProjectName();
    SaveProject();
    Toast("NEW: " + g_projName + " (the other one is saved: OPEN)", 4);
}
static void SaveProjectAs(const std::string& name) {
    std::string n = SafeName(name);
    if (n.empty()) { Toast("Give it a name (letters, numbers)"); return; }
    g_projName = n;
    SaveProject();
    Toast("Saved as " + n, 3);
}
static void OpenProject(const std::string& name) {
    if (name == g_projName) return;
    std::string d;
    if (!ReadAllFile(g_data + "projects/" + name + ".json", d)) { Toast("Could not read " + name); return; }
    SaveProject();
    ResetProject();
    WriteAllFile(g_data + "project.json", d);
    g_projName = name;
    WriteAllFile(g_data + "current.txt", name);
    LoadProject();
    Toast("OPEN: " + name, 3);
}
static void DeleteEverything() {   // every project and the clips Pocket keeps; the exported videos stay
    ResetProject();
    std::error_code ec;
    std::filesystem::remove_all(g_data + "projects", ec);
    std::filesystem::remove_all(g_data + "media", ec);
    std::filesystem::remove(g_data + "project.json", ec);
    std::filesystem::remove(g_data + "current.txt", ec);
    std::filesystem::create_directories(g_data + "media", ec);
    g_projName = "My project";
    SaveProject();
    Toast("Everything deleted: a new empty project (the exported videos are kept)", 5);
}
// ---- a name typed on the screen keys (or the PC keyboard)
static bool g_nameOn = false; static std::string g_nameText;

// ---------------------------------------------------------------- input (fingers, or the mouse on the PC)
struct TouchPt { int id; Vector2 p; float force = 1; };
#if defined(PLATFORM_ANDROID)
typedef struct { int id; float x, y, force; } PinguusTouch;   // deps/raylib-5.5 rcore_android.c (PINGUUS POCKET PATCH)
extern "C" int PinguusTakeDowns(PinguusTouch* out, int max);
extern "C" float PinguusForce(int index);
#endif
static std::vector<TouchPt> g_tp, g_prevTp;
static bool g_fakeOn = false;
static std::vector<TouchPt> g_fake;            // self test
static Vector2 g_off{}; static float g_scale = 1;
static Camera2D g_cam{};   // the logical screen on the real one (drawing into a texture resets it)
static float g_wheel = 0;
static Vector2 ToLogical(Vector2 p) { return { (p.x - g_off.x) / g_scale, (p.y - g_off.y) / g_scale }; }
static void PollTouches() {
    g_prevTp = g_tp; g_tp.clear();
    g_wheel = GetMouseWheelMove();
    if (g_fakeOn) { g_tp = g_fake; return; }
#if defined(PLATFORM_ANDROID)
    int n = GetTouchPointCount();
    for (int i = 0; i < n; i++) g_tp.push_back({ GetTouchPointId(i), ToLogical(GetTouchPosition(i)), PinguusForce(i) });
    PinguusTouch d[32];
    int nd = PinguusTakeDowns(d, 32);
    for (int k = 0; k < nd; k++) {   // a finger that touched since the last frame: its force, and quick taps (already up) are still seen once
        bool there = false;
        for (auto& t : g_tp) if (t.id == d[k].id) { t.force = d[k].force; there = true; }
        if (!there) g_tp.push_back({ d[k].id, ToLogical({ d[k].x, d[k].y }), d[k].force });
    }
#elif defined(PLATFORM_WEB)
    float pt[10 * 3];   // a phone's fingers, or the mouse (pocket.js keeps quick taps for one frame)
    int n = js_pointers(pt, 10);
    for (int i = 0; i < n; i++) { int id; memcpy(&id, &pt[i * 3], 4); g_tp.push_back({ id, ToLogical({ pt[i * 3 + 1], pt[i * 3 + 2] }) }); }
#else
    if (IsMouseButtonDown(MOUSE_BUTTON_LEFT)) g_tp.push_back({ 0, ToLogical(GetMousePosition()) });
#endif
}
static bool WasDown(int id) { for (auto& t : g_prevTp) if (t.id == id) return true; return false; }
static const TouchPt* Finger(int id) { for (auto& t : g_tp) if (t.id == id) return &t; return nullptr; }
static bool g_eaten = false;    // a widget took this frame's new touch
static bool Tapped(Rectangle r) {   // a finger just touched inside r
    if (g_eaten) return false;
    for (auto& t : g_tp) if (!WasDown(t.id) && CheckCollisionPointRec(t.p, r)) { g_eaten = true; return true; }
    return false;
}
static const TouchPt* Held(Rectangle r) { for (auto& t : g_tp) if (CheckCollisionPointRec(t.p, r)) return &t; return nullptr; }

// ---------------------------------------------------------------- widgets
static bool IconButton(Rectangle r, int icon, bool on, Color onCol = ui::ACCENT, const char* label = nullptr, bool enabled = true) {
    bool held = enabled && Held(r) != nullptr;
    ui::Box(r, on ? onCol : held ? ui::FIELD_HI : ui::FIELD);
    ui::BoxLine(r, on ? onCol : ui::BORDER);
    Color ic = !enabled ? ui::FAINT : on ? ui::INK : ui::TEXT;
    if (label) {
        float tw = ui::TextW(label) + (icon >= 0 ? 30 : 0);
        if (tw > r.width - 8 && icon >= 0) { DrawIconCentered(icon, r, 2, ic); }
        else {
            float x = r.x + (r.width - tw) / 2;
            if (icon >= 0) { DrawIcon(icon, x, r.y + (r.height - 24) / 2, 2, ic); x += 30; }
            ui::Text(x, r.y + (r.height - 20) / 2, label, 20, ic);
        }
    } else DrawIconCentered(icon, r, r.height >= 64 ? 3 : 2, ic);
    return enabled && Tapped(r);
}
// A value you drag with a finger. Double tap = back to the default.
static const void* g_slActive = nullptr; static int g_slFinger = -1;
static const void* g_slLastTap = nullptr; static double g_slLastTapT = 0;
static bool Slider(Rectangle r, const char* label, float* v, float mn, float mx, const char* fmt, float def, bool logScale = false) {
    bool changed = false;
    auto toK = [&](float x) { return logScale ? (std::log(x / mn) / std::log(mx / mn)) : (x - mn) / (mx - mn); };
    auto fromK = [&](float k) { k = std::clamp(k, 0.0f, 1.0f); return logScale ? mn * std::pow(mx / mn, k) : mn + (mx - mn) * k; };
    if (!g_slActive && !g_eaten) for (auto& t : g_tp) if (!WasDown(t.id) && CheckCollisionPointRec(t.p, r)) {
        g_eaten = true;
        if (g_slLastTap == v && GetTime() - g_slLastTapT < 0.35) { *v = def; changed = true; g_slLastTap = nullptr; break; }
        g_slLastTap = v; g_slLastTapT = GetTime();
        g_slActive = v; g_slFinger = t.id; break;
    }
    if (g_slActive == v) {
        const TouchPt* f = Finger(g_slFinger);
        if (!f) g_slActive = nullptr;
        else { float nv = fromK((f->p.x - r.x) / r.width); if (nv != *v) { *v = nv; changed = true; } }
    }
    ui::Box(r, ui::BG);
    ui::Box({ r.x, r.y, r.width * std::clamp(toK(*v), 0.0f, 1.0f), r.height }, g_slActive == v ? ui::ACCENT : Color{ 70, 140, 90, 255 });
    ui::BoxLine(r, ui::BORDER);
    char b[48]; snprintf(b, sizeof(b), fmt, *v);
    ui::Text(r.x + 10, r.y + (r.height - 20) / 2, label, 20, ui::TEXT);
    ui::Text(r.x + r.width - 10 - ui::TextW(b), r.y + (r.height - 20) / 2, b, 20, ui::VALUE);
    return changed;
}
static bool Toggle(Rectangle r, const char* label, bool* v, int icon = -1) {
    if (IconButton(r, icon, *v, ui::ACCENT2, label)) { *v = !*v; return true; }
    return false;
}
static bool Cycle(Rectangle r, const char* label, int* v, const std::vector<const char*>& names, int icon = -1) {
    std::string s = std::string(label) + ": " + names[std::clamp(*v, 0, (int)names.size() - 1)];
    if (IconButton(r, icon, false, ui::ACCENT, s.c_str())) { *v = (*v + 1) % (int)names.size(); return true; }
    return false;
}

// A column of controls that scrolls (wheel on PC; the bar on the right with a finger)
struct Flow {
    Rectangle area; float y, scroll; int cols; float gap = 8, rowH = 64;
    int col = 0; float rowY = 0;
    float* scrollVar;
    Flow(Rectangle a, float* sc, int c) : area(a), y(a.y - *sc), scroll(*sc), cols(c), scrollVar(sc) { rowY = y; }
    float cw() const { return (area.width - 44 - gap * (cols - 1)) / cols; }
    Rectangle cell(float h = 64) {   // next cell in the grid
        if (col == 0) rowY = y;
        Rectangle r = { area.x + col * (cw() + gap), rowY, cw(), h };
        col++;
        if (col >= cols) { col = 0; y = rowY + h + gap; }
        else y = std::max(y, rowY + h + gap);
        return r;
    }
    Rectangle wide(float h = 64) {   // a full row
        if (col != 0) { col = 0; }
        Rectangle r = { area.x, y, area.width - 44, h }; y += h + gap; rowY = y; return r;
    }
    void label(const char* s) { if (col != 0) col = 0; ui::Text(area.x, y + 6, s, 20, ui::ACCENT); y += 32; rowY = y; }
    bool visible(Rectangle r) const { return r.y + r.height > area.y && r.y < area.y + area.height; }
    void finish() {
        float content = y + scroll - area.y;
        float maxS = std::max(0.0f, content - area.height);
        Rectangle bar = { area.x + area.width - 34, area.y, 34, area.height };
        ui::Box(bar, ui::PANEL2);
        if (maxS > 0) {
            float th = std::max(60.0f, area.height * area.height / content);
            float ty = area.y + (area.height - th) * (scroll / maxS);
            ui::Box({ bar.x + 4, ty, bar.width - 8, th }, ui::FIELD_HI);
            if (const TouchPt* f = Held(bar)) *scrollVar = std::clamp((f->p.y - area.y - th / 2) / (area.height - th) * maxS, 0.0f, maxS);
            if (g_wheel != 0) *scrollVar = std::clamp(*scrollVar - g_wheel * 80, 0.0f, maxS);
        } else *scrollVar = 0;
    }
};

// ---------------------------------------------------------------- the picture
static RenderTexture2D g_view_rt{};
static void OutputSize(int& W, int& H) { W = g_format == 1 ? 720 : g_format == 2 ? 720 : 1280; H = g_format == 0 ? 720 : g_format == 1 ? 1280 : 720; }

static Texture2D& PadTexture(Pad& p, int frame) {
    frame = std::clamp(frame, 0, std::max(0, p.fn - 1));
    if (p.fn <= 0) return p.tex;
    bool rgba = p.alpha.size() >= (size_t)p.fw * p.fh * (frame + 1);
    int fmt = rgba ? PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 : PIXELFORMAT_UNCOMPRESSED_R8G8B8;
    if (p.tex.id && (p.tex.width != p.fw || p.tex.height != p.fh || p.tex.format != fmt)) { UnloadTexture(p.tex); p.tex.id = 0; }
    const uint8_t* px = &p.frames[(size_t)p.fw * p.fh * 3 * frame];
    static std::vector<uint8_t> rgbaBuf;
    if (rgba && (!p.tex.id || p.texFrame != frame)) {   // RGB + alpha -> RGBA for this frame
        size_t n = (size_t)p.fw * p.fh; rgbaBuf.resize(n * 4);
        const uint8_t* a = &p.alpha[n * frame];
        for (size_t i = 0; i < n; i++) { rgbaBuf[i * 4] = px[i * 3]; rgbaBuf[i * 4 + 1] = px[i * 3 + 1]; rgbaBuf[i * 4 + 2] = px[i * 3 + 2]; rgbaBuf[i * 4 + 3] = a[i]; }
        px = rgbaBuf.data();
    }
    if (!p.tex.id) {
        Image im{ (void*)px, p.fw, p.fh, 1, fmt };
        p.tex = LoadTextureFromImage(im);
        SetTextureFilter(p.tex, TEXTURE_FILTER_BILINEAR);
        p.texFrame = frame;
    } else if (p.texFrame != frame) { UpdateTexture(p.tex, px); p.texFrame = frame; }
    return p.tex;
}
static Texture2D& ScrubTexture(Pad& p, double t) {
    int frame = std::clamp((int)(t * p.sfps), 0, std::max(0, p.sn - 1));
    if (p.scrubTex.id && (p.scrubTex.width != p.sw || p.scrubTex.height != p.sh)) { UnloadTexture(p.scrubTex); p.scrubTex.id = 0; }
    const uint8_t* px = &p.scrub[(size_t)p.sw * p.sh * 3 * frame];
    if (!p.scrubTex.id) { Image im{ (void*)px, p.sw, p.sh, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8 }; p.scrubTex = LoadTextureFromImage(im); SetTextureFilter(p.scrubTex, TEXTURE_FILTER_BILINEAR); p.scrubFrame = frame; }
    else if (p.scrubFrame != frame) { UpdateTexture(p.scrubTex, px); p.scrubFrame = frame; }
    return p.scrubTex;
}
static int FrameFor(const Pad& p, double age, double rate) {
    if (p.fn <= 1 || p.still) return 0;
    int f = (int)(age * p.vfps * rate);
    return p.gif ? f % p.fn : std::min(f, p.fn - 1);
}
static void DrawPadPicture(Pad& p, int frame, Rectangle r, Color tint) {   // plain picture covering r (pads, lists)
    if (!p.used || p.fn <= 0) return;
    Texture2D& t = PadTexture(p, frame);
    float ta = (float)t.width / t.height, ra = r.width / r.height;
    Rectangle src = { 0, 0, (float)t.width, (float)t.height };
    if (p.look.fit == 1) {   // whole, centered
        Rectangle d = ta > ra ? Rectangle{ r.x, r.y + (r.height - r.width / ta) / 2, r.width, r.width / ta } : Rectangle{ r.x + (r.width - r.height * ta) / 2, r.y, r.height * ta, r.height };
        DrawTexturePro(t, src, d, { 0, 0 }, 0, tint);
        return;
    }
    if (ta > ra) { src.width = t.height * ra; src.x = (t.width - src.width) / 2; } else { src.height = t.width / ra; src.y = (t.height - src.height) / 2; }
    DrawTexturePro(t, src, r, { 0, 0 }, 0, tint);
}
static double SoundSec(const Pad& p) { return p.full ? std::max(0.05, (p.out - p.in) / PadRate(p)) : 0.6; }
// Time inside the current hit (a loop starts again every turn) and its picture
static double HitAge(const LastHit& lh, int64_t now) {
    if (lh.clock < 0 || lh.clock > now) return 1e9;
    double age = (now - lh.clock) / (double)PSR;
    if (lh.period > 0) age = std::fmod(age, lh.period / (double)PSR);
    return age;
}
static int PadFrame(int i, const LastHit& lh, double age) {
    Pad& p = g_pad[i];
    if (p.fn <= 1 || p.still || age > 1e8) return 0;
    switch (p.look.vidSpeed) {
    case 0: return FrameFor(p, age, 1.0);
    case 2: {   // stretched over the note or the loop turn
        double span = lh.period > 0 ? lh.period / (double)PSR : (lh.end > lh.clock && lh.end < (int64_t)1e17 ? (lh.end - lh.clock) / (double)PSR : SoundSec(p));
        int f = (int)(age / std::max(0.05, span) * p.fn);
        return p.gif ? f % p.fn : std::clamp(f, 0, p.fn - 1);
    }
    default: return FrameFor(p, age, PadRate(p));
    }
}
static PadMoment MomentOf(int i, const LastHit& lh, int64_t now) {
    Pad& p = g_pad[i];
    PadMoment m;
    double age = HitAge(lh, now);
    m.playing = lh.clock >= 0 && lh.clock <= now && now < lh.end;
    m.age = age; m.count = lh.count; m.time = now / (double)PSR;
    m.semis = p.tune;
    m.tex = PadTexture(p, PadFrame(i, lh, m.playing ? age : 0));
    return m;
}
static Rectangle BoxRect(const Box01& b, int W, int H) { return { b.x * W, b.y * H, b.w * W, b.h * H }; }

// The video frame of `now` (engine clock) into the bound target, W x H
// VIDEO PER GROUP: the group of the last hit (live: or the group just picked on screen)
static int VideoGroup(const LastHit* last, int64_t now, int live) {   // live: 0 export, 1 on screen, 2 the layout screen
    if (!g_groupVideo) return -1;
    if (live == 2) return g_group;
    int vg = -1; int64_t bc = -1;
    for (int i = 0; i < NPAD; i++) if (g_pad[i].used && g_pad[i].fn > 0 && last[i].clock >= 0 && last[i].clock <= now && last[i].clock > bc) { bc = last[i].clock; vg = i / GPADS; }
    if (live && (vg < 0 || g_groupAt >= bc)) vg = g_group;
    if (vg < 0) {   // nothing hit yet: the group of the first pad with a picture
        vg = g_group;
        bool has = false; for (int k = 0; k < GPADS; k++) has |= g_pad[g_group * GPADS + k].used && g_pad[g_group * GPADS + k].fn > 0;
        if (!has) for (int i = 0; i < NPAD; i++) if (g_pad[i].used && g_pad[i].fn > 0) { vg = i / GPADS; break; }
    }
    return vg;
}
static bool InVideoGroup(int pad, int vg) { return vg < 0 || pad / GPADS == vg; }
static void Compose(const LastHit* last, int64_t now, int W, int H, int pat, int live = 0) {
    ClearBackground(Color{ 10, 10, 14, 255 });
    struct EditFlag { EditFlag(bool on) { g_lookEditing = on; } ~EditFlag() { g_lookEditing = false; } } editFlag(live == 2);
    bool any = false;
    if (g_view == 0) {
        int vg = VideoGroup(last, now, live);
        for (int k = 0; k < NPAD; k++) {
            int i = g_order[k];
            Pad& p = g_pad[i];
            if (!p.used || p.fn <= 0 || !InVideoGroup(i, vg)) continue;
            any = true;
            DrawLook(p.look, MomentOf(i, last[i], now), BoxRect(BoxRef(i, pat), W, H), H, kPadColors[i]);
        }
    } else {
        int best = -1; int64_t bc = -1;
        for (int i = 0; i < NPAD; i++) if (g_pad[i].used && g_pad[i].fn > 0 && last[i].clock >= 0 && last[i].clock <= now && last[i].clock > bc) { bc = last[i].clock; best = i; }
        if (best >= 0) { PadLook L = g_pad[best].look; L.box = { 0, 0, 1, 1 }; L.idle = 0; DrawLook(L, MomentOf(best, last[best], now), { 0, 0, (float)W, (float)H }, H, kPadColors[best]); any = true; }
    }
    (void)any;
}
// New pads get a box: the template re-laid for every pad with a picture
static void ApplyLayout(int layout) {
    int W, H; OutputSize(W, H);
    std::vector<int> used;
    for (int k = 0; k < NPAD; k++) { int i = g_order[k]; if (g_pad[i].used && g_pad[i].fn > 0 && (!g_groupVideo || i / GPADS == g_group)) used.push_back(i); }
    if (g_groupVideo) g_layoutG[g_group] = layout;
    std::reverse(used.begin(), used.end());   // the cells follow the LAYERS: the one in front (top of the list) = cell 1
    int pat = CurPattern();
    for (size_t k = 0; k < used.size(); k++) BoxRef(used[k], pat) = LayoutBox(layout, (int)k, (int)used.size(), (float)W / H);
    g_layout = layout;
    g_layoutCustom = false;
    Dirty();
}

// ---------------------------------------------------------------- export
struct ExportJob {
    bool on = false, done = false, ok = false;
    std::unique_ptr<Engine> eng;
    VideoWriter* vw = nullptr;
    RenderTexture2D rt{};
    int W = 1280, H = 720, fps = 30, frame = 0, total = 0;
    std::string path;
};
static ExportJob g_exp;
static int g_expLoops = 1;
static bool g_expSong = false;
static void ExportStart() {
    ExportJob& E = g_exp;
    OutputSize(E.W, E.H);
    E.eng.reset(new Engine());
    E.eng->copyFrom(g_eng);
    E.eng->playing = true; E.eng->metro = false; E.eng->pos = 0; E.eng->pass = 0;
    double secs = 0;
    if (g_expSong && !E.eng->chain.empty()) {
        E.eng->songMode = true; E.eng->chainPos = 0; E.eng->cur = E.eng->chain[0];
        for (int c : E.eng->chain) secs += E.eng->loopLenOf(c) / (double)PSR;
    } else {
        E.eng->songMode = false;
        secs = E.eng->loopLen() / (double)PSR * g_expLoops;
    }
    E.total = (int)((secs + 0.6) * E.fps);
    time_t t = time(nullptr); char nb[64]; strftime(nb, sizeof(nb), "pocket_%Y%m%d_%H%M%S.mp4", localtime(&t));
#if defined(PLATFORM_ANDROID)
    E.path = g_test.on ? g_test.out + "/export.mp4" : g_data + "export.mp4";
#elif defined(PLATFORM_WEB)
    E.path = g_data + "exports/" + nb;   // a name only: the MP4 stays in the browser until SAVE / SHARE
#else
    plat::MakeDirs(g_data + "exports");
    E.path = g_data + "exports/" + nb;
#endif
    E.vw = WriterOpen(E.path, E.W, E.H, E.fps);
    if (!E.vw) { Toast("Could not start the video encoder"); return; }
    if (E.rt.id && (E.rt.texture.width != E.W || E.rt.texture.height != E.H)) { UnloadRenderTexture(E.rt); E.rt.id = 0; }
    if (!E.rt.id) E.rt = LoadRenderTexture(E.W, E.H);
    E.frame = 0; E.on = true; E.done = false; E.ok = false;
    if (g_rackExp.ready) { g_rackExp.size(E.W, E.H); g_rackExp.reset(); g_rackExp.presetIdx = 0; }
}
#if defined(PLATFORM_WEB)
static bool WriterBusy() { return js_writer_busy() != 0; }   // the browser's encoder is behind: wait a frame
#else
static bool WriterBusy() { return false; }
#endif
// ---- LIVE TAKE: the picture of the video and the sound that goes out, while you play
static VideoWriter* g_takeW = nullptr;
static RenderTexture2D g_takeRt{};
static int64_t g_takeAudio = 0, g_takeFrames = 0;
static double g_takeStart = 0;
static const int TAKE_FPS = 30;
static void TakeStart() {
    int W, H; OutputSize(W, H);
    time_t t = time(nullptr); char nb[64]; strftime(nb, sizeof(nb), "take_%Y%m%d_%H%M%S.mp4", localtime(&t));
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
    plat::MakeDirs(g_data + "exports");
#elif defined(PLATFORM_ANDROID)
    mkdir((g_data + "exports").c_str(), 0755);
#endif
    g_exp.path = g_data + "exports/" + nb;
    g_takeW = WriterOpen(g_exp.path, W, H, TAKE_FPS);
    if (!g_takeW) { Toast("Could not start the video encoder"); return; }
    if (g_takeRt.id && (g_takeRt.texture.width != W || g_takeRt.texture.height != H)) { UnloadRenderTexture(g_takeRt); g_takeRt.id = 0; }
    if (!g_takeRt.id) g_takeRt = LoadRenderTexture(W, H);
    { std::lock_guard<std::mutex> l(g_takeM); g_takeBuf.clear(); }
    g_takeAudio = g_takeFrames = 0; g_takeStart = GetTime();
    g_take = true;
    g_exp.done = false;
    Toast("LIVE TAKE: play! Tap STOP TAKE (top right) to finish", 4);
}
static void TakeStep(LastHit* last, int64_t now, int pat) {
    if (!g_take || !g_takeW) return;
    std::vector<float> a;
    { std::lock_guard<std::mutex> l(g_takeM); a.swap(g_takeBuf); }
    if (!a.empty()) { WriterAudio(g_takeW, a.data(), (int)(a.size() / 2)); g_takeAudio += (int64_t)(a.size() / 2); }
    int64_t want = g_takeAudio * TAKE_FPS / PSR;   // the sound keeps the time: a slow frame is shown twice
    if (g_takeFrames >= want) return;
    int W = g_takeRt.texture.width, H = g_takeRt.texture.height;
    BeginTextureMode(g_takeRt);
    if (g_view_rt.id && g_view_rt.texture.width == W && g_view_rt.texture.height == H) Rack::Blit(g_view_rt.texture, W, H);   // what is on screen, VIDEO FX included
    else Compose(last, now, W, H, pat, 1);
    EndTextureMode();
    Image img = LoadImageFromTexture(g_takeRt.texture);
    std::vector<uint8_t> flipped((size_t)W * H * 4);
    const uint8_t* src = (const uint8_t*)img.data;
    for (int y = 0; y < H; y++) memcpy(&flipped[(size_t)y * W * 4], src + (size_t)(H - 1 - y) * W * 4, (size_t)W * 4);
    UnloadImage(img);
    while (g_takeFrames < want) { WriterFrame(g_takeW, flipped.data()); g_takeFrames++; }
}
static void TakeStop() {
    g_take = false;
    bool ok = g_takeW && g_takeFrames > 0 && WriterClose(g_takeW);
    g_takeW = nullptr;
    g_exp.ok = ok; g_exp.done = true; g_exp.on = false;
    Toast(ok ? "Take ready: SAVE or SHARE it" : "The take could not be written");
}
static void ExportStep() {
    ExportJob& E = g_exp;
    if (!E.on) return;
    double start = GetTime();
    std::vector<float> buf;
    std::vector<uint8_t> flipped((size_t)E.W * E.H * 4);
    int tail = (int)(0.6 * E.fps);
    while (E.frame < E.total && GetTime() - start < 0.05 && !WriterBusy()) {
        int64_t target = (int64_t)E.frame * PSR / E.fps + 44;   // the sound up to this frame (+1 ms: a hit on the frame shows on it)
        int64_t need = target - E.eng->clock;
        if (need > 0) {
            buf.assign((size_t)need * 2, 0.0f);
            if (E.frame >= E.total - tail) E.eng->playing = false;   // the end: let the sounds ring out, no new hits
            for (int64_t k = 0; k < need; k += 1024) E.eng->render(&buf[(size_t)k * 2], (int)std::min<int64_t>(1024, need - k));
            WriterAudio(E.vw, buf.data(), (int)need);
        }
        BeginTextureMode(E.rt);
        Compose(E.eng->last, E.eng->clock, E.W, E.H, E.eng->cur);
        EndTextureMode();
#if !defined(PLATFORM_WEB)
        if (g_rackUser.on && g_rackExp.ready) {
            RackBeat bt; bt.playing = true; bt.beatsPerBar = E.eng->beats;
            bt.beat = (double)E.eng->clock / std::max<int64_t>(1, E.eng->beatLen());
            Texture2D& o = g_rackExp.process(E.rt.texture, E.W, E.H, 1.0 / E.fps, E.frame / (double)E.fps, bt, g_rackUser);
            BeginTextureMode(E.rt); Rack::Blit(o, E.W, E.H); EndTextureMode();
        }
#endif
        Image img = LoadImageFromTexture(E.rt.texture);
        const uint8_t* src = (const uint8_t*)img.data;
        for (int y = 0; y < E.H; y++) memcpy(&flipped[(size_t)y * E.W * 4], src + (size_t)(E.H - 1 - y) * E.W * 4, (size_t)E.W * 4);
        UnloadImage(img);
        WriterFrame(E.vw, flipped.data());
        E.frame++;
    }
    if (E.frame >= E.total) {
        E.ok = WriterClose(E.vw); E.vw = nullptr;
        E.on = false; E.done = true;
        Toast(E.ok ? "Video ready" : "The video could not be written");
    }
}

// ---------------------------------------------------------------- screens
enum Screen { MAIN, EDIT, EXPORT, FX };
static Screen g_screen = MAIN;
static int g_edit = 0, g_tab = 0;
static float g_editScroll = 0;
static bool g_editZoom = false, g_pickColor = false, g_editMode = false, g_layoutMode = false, g_importMenu = false, g_mixMode = false;
static int g_dragHandle = -1, g_dragFinger = -1;
static double g_dragT = -1;            // time shown while trimming
static double g_clearArm = 0;
static int g_selBox = -1;              // layout mode: the box being moved
struct BoxDrag { int finger = -1, finger2 = -1; Vector2 a{}, b{}; Box01 orig; int mode = 0; float dist0 = 0; };   // mode 1 move, 2 corner, 3 pinch
static BoxDrag g_bd;
struct PadPress { int finger, pad; double t; Vector2 at; bool done; };
static std::vector<PadPress> g_presses;
static double g_micStart = 0;

// ---- layout of the main screen, lying or standing
struct MainRects { std::vector<Rectangle> bar; Rectangle preview, pats, lane, pads, groups; float pad; };
static void ApplyLayout(int layout);
static float g_layerScroll = 0;
// LAYERS (layout screen), like a paint program: the TOP of the list is in FRONT (drawn last, over the
// others) and is cell 1 of a grid template; the bottom is behind. Drag the handle to move a layer;
// the arrows move it one place; FIT (whole) / FILL (cut to the box).
static Rectangle g_canvasDst{};   // where the video is drawn on the main screen (the self test aims at it)
static int g_layerDrag = -1, g_layerFinger = -1; static float g_layerDragY = 0, g_layerGrab = 0;
static std::vector<int> LayerList() {   // the pads with a picture in the group on screen, front first
    std::vector<int> v;
    for (int k = NPAD - 1; k >= 0; k--) { int i = g_order[k]; if (g_pad[i].used && g_pad[i].fn > 0 && InVideoGroup(i, g_groupVideo ? g_group : -1)) v.push_back(i); }
    return v;
}
static void SetLayerOrder(const std::vector<int>& front) {   // the group's pads keep their places in g_order, in this order
    std::vector<int> slots;
    for (int k = 0; k < NPAD; k++) if (std::find(front.begin(), front.end(), g_order[k]) != front.end()) slots.push_back(k);
    for (size_t n = 0; n < front.size() && n < slots.size(); n++) g_order[slots[slots.size() - 1 - n]] = front[n];   // the first of the list in the last (front) place
    if (!g_layoutCustom) ApplyLayout(g_groupVideo ? g_layoutG[g_group] : g_layout);   // a template: the cells follow at once
    Dirty();
}
// a box that went off the video (or became tiny / huge): back in the middle, a size you can see, chosen
static void RecenterBox(int i, int cur) {
    Box01& b = BoxRef(i, cur);
    b.w = std::clamp(b.w, 0.15f, 1.0f); b.h = std::clamp(b.h, 0.15f, 1.0f);
    b.x = (1 - b.w) / 2; b.y = (1 - b.h) / 2;
    g_selBox = i; g_layoutCustom = true; Dirty();
    Toast("Pad " + std::string(1, (char)('A' + i / GPADS)) + kKoLabel[i % GPADS] + " is back in the middle of the video");
}
static void DrawLayers(const MainRects& M, int cur) {
    Rectangle area = { M.pads.x - 8, M.pads.y - 4, M.pads.width + 16, M.pads.height + 8 };
    ui::Box(area, ui::PANEL); ui::BoxLine(area, ui::VALUE, 0, 2);
    ui::Text(area.x + 12, area.y + 8, std::string("LAYERS") + (g_groupVideo ? std::string(" ") + (char)('A' + g_group) : std::string("")), 20, ui::VALUE);
    ui::Text(area.x + 130, area.y + 8, ui::Ellipsis(g_selBox >= 0 ? "only the chosen one moves" : "top = in front + cell 1", area.width - 142), 20, g_selBox >= 0 ? ui::VALUE : ui::DIM);
    std::vector<int> list = LayerList();
    Rectangle box = { area.x + 8, area.y + 40, area.width - 16, area.height - 48 };
    auto eatRest = [&] { for (auto& t : g_tp) if (CheckCollisionPointRec(t.p, area)) g_eaten = true; };   // after the list's own buttons: nothing under it reacts
    if (list.empty()) { g_layerDrag = -1; ui::TextCenter(box, "No pictures in this group", 20, ui::DIM); eatRest(); return; }
    float rh = 64, step = rh + 6, total = list.size() * step;
    // the finger that holds a handle
    const TouchPt* drag = nullptr;
    for (auto& t : g_tp) if (t.id == g_layerFinger) drag = &t;
    if (g_layerDrag >= 0 && !drag) {   // let go: the layer goes where it was dropped
        auto it = std::find(list.begin(), list.end(), g_layerDrag);
        if (it != list.end()) {
            int from = (int)(it - list.begin());
            int to = std::clamp((int)std::floor((g_layerDragY - box.y + g_layerScroll + step / 2) / step), 0, (int)list.size() - 1);
            if (to != from) { list.erase(list.begin() + from); list.insert(list.begin() + to, g_layerDrag); SetLayerOrder(list); }
        }
        g_layerDrag = -1; g_layerFinger = -1;
    }
    if (drag) {
        g_layerDragY = drag->p.y - g_layerGrab;
        if (drag->p.y < box.y + 30) g_layerScroll -= 8; else if (drag->p.y > box.y + box.height - 30) g_layerScroll += 8;   // near the edge: the list scrolls
    } else {   // scroll with a finger (not on a handle) or the wheel
        for (auto& t : g_tp) if (CheckCollisionPointRec(t.p, box)) { for (auto& o : g_prevTp) if (o.id == t.id) g_layerScroll -= t.p.y - o.p.y; }
        g_layerScroll -= GetMouseWheelMove() * 40;
    }
    g_layerScroll = std::clamp(g_layerScroll, 0.0f, std::max(0.0f, total - box.height));
    int dragFrom = -1, dragTo = -1;
    if (g_layerDrag >= 0) {
        auto it = std::find(list.begin(), list.end(), g_layerDrag);
        if (it != list.end()) { dragFrom = (int)(it - list.begin()); dragTo = std::clamp((int)std::floor((g_layerDragY - box.y + g_layerScroll + step / 2) / step), 0, (int)list.size() - 1); }
    }
    BeginScissorMode((int)(box.x * g_scale + g_off.x), (int)(box.y * g_scale + g_off.y), (int)(box.width * g_scale), (int)(box.height * g_scale));
    auto drawRow = [&](int n, int i, float y, bool lifted) {
        Pad& p = g_pad[i];
        Rectangle r = { box.x, y, box.width, rh };
        bool sel = g_selBox == i;
        ui::Box(r, lifted ? Color{ 80, 80, 110, 255 } : sel ? Color{ 60, 60, 80, 255 } : ui::PANEL2);
        if (sel || lifted) DrawRectangleLinesEx(r, 2, WHITE);
        Rectangle hd = { r.x, r.y, 44, rh };   // the handle
        ui::Box(hd, Color{ 40, 40, 48, 255 });
        for (int l = 0; l < 3; l++) DrawRectangle((int)(hd.x + 10), (int)(hd.y + rh / 2 - 10 + l * 9), 24, 4, lifted ? WHITE : ui::DIM);
        ui::Box({ r.x + 48, r.y, 36, rh }, kPadColors[i]); ui::TextCenter({ r.x + 48, r.y, 36, rh }, std::to_string(n + 1), 20, ui::INK);
        Rectangle th = { r.x + 90, r.y + 4, 64, rh - 8 };
        DrawRectangleRec(th, Color{ 20, 20, 24, 255 });
        DrawPadPicture(p, 0, th, WHITE);
        float bw = 42, bx = r.x + r.width - (bw + 6) * 4;
        std::string nm = std::string(1, (char)('A' + i / GPADS)) + kKoLabel[i % GPADS] + " " + p.name;
        ui::Text(th.x + th.width + 8, r.y + rh / 2 - 10, ui::Ellipsis(nm, bx - th.x - th.width - 16), 20, ui::TEXT);
        if (lifted) return;
        if (IconButton({ bx, r.y + 6, bw, rh - 12 }, IC_UP, false, ui::ACCENT, nullptr, n > 0)) { std::vector<int> v = list; std::swap(v[n], v[n - 1]); SetLayerOrder(v); }
        if (IconButton({ bx + bw + 6, r.y + 6, bw, rh - 12 }, IC_DOWN, false, ui::ACCENT, nullptr, n + 1 < (int)list.size())) { std::vector<int> v = list; std::swap(v[n], v[n + 1]); SetLayerOrder(v); }
        if (IconButton({ bx + (bw + 6) * 2, r.y + 6, bw, rh - 12 }, -1, p.look.fit == 1, ui::VALUE, p.look.fit == 1 ? "FIT" : "FILL")) { p.look.fit = p.look.fit == 1 ? 0 : 1; Dirty(); }
        if (IconButton({ bx + (bw + 6) * 3, r.y + 6, bw, rh - 12 }, IC_FIT, false, ui::ROSE, nullptr)) RecenterBox(i, cur);   // lost? back in the middle of the video
        if (g_layerDrag < 0) for (auto& t : g_tp) if (!WasDown(t.id) && CheckCollisionPointRec(t.p, hd) && CheckCollisionPointRec(t.p, box)) { g_layerDrag = i; g_layerFinger = t.id; g_layerGrab = t.p.y - r.y; g_layerDragY = r.y; g_selBox = i; }
        if (Tapped({ r.x + 48, r.y, bx - r.x - 48, r.height })) g_selBox = sel ? -1 : i;   // tap again: none chosen
    };
    for (int n = 0, slot = 0; n < (int)list.size(); n++) {
        if (n == dragFrom) continue;
        if (slot == dragTo && dragFrom >= 0) slot++;   // the gap where the dragged one will land
        float y = box.y + slot * step - g_layerScroll;
        if (y + rh >= box.y && y <= box.y + box.height) drawRow(n, list[n], y, false);
        slot++;
    }
    if (dragFrom >= 0) drawRow(dragTo, list[dragFrom], g_layerDragY, true);
    EndScissorMode();
    eatRest();
}
static MainRects MainLayout(int nButtons, const std::vector<float>& widths) {
    MainRects m;
    float bh = 72, y = 6, x = 12 + 72 + 8;   // the Pinguus logo sits at the left of the first row
    float k = 1;                              // lying: squeeze the buttons a little so they stay in one row
    if (!g_portrait) { float sum = 0; for (int i = 0; i < nButtons; i++) sum += widths[i]; float room = LW - 12 - x - 8 * (nButtons - 1); if (sum > room) k = std::max(0.72f, room / sum); }
    for (int i = 0; i < nButtons; i++) {
        float bw = std::floor(widths[i] * k);
        if (x + bw > LW - 12) { x = 12; y += bh + 8; }
        m.bar.push_back({ x, y, bw, bh });
        x += bw + 8;
    }
    float top = y + bh + 12;
    // like the EP-133 K.O. II: the groups A B C D (and the sound switch), then 3 x 4 pads
    if (!g_portrait) {
        m.pad = std::min(150.0f, (LH - top - 64 - 24 - 24) / 4);
        float pw = std::max(m.pad * 3 + 16, 430.0f);
        m.groups = { 24, top + 8, pw, 52 };
        m.pads = { 24 + (pw - (m.pad * 3 + 16)) / 2, top + 68, m.pad * 3 + 16, m.pad * 4 + 24 };
        float rx = 24 + pw + 24;
        m.lane = { rx, LH - 70, LW - rx - 16, 60 };
        m.pats = { rx, m.lane.y - 64, LW - rx - 16, 56 };
        m.preview = { rx, top, LW - rx - 16, m.pats.y - 8 - top };
    } else {
        m.pad = std::min((LW - 48 - 16) / 3.0f, 150.0f);
        float padsH = m.pad * 4 + 24;
        m.pads = { (LW - (m.pad * 3 + 16)) / 2, LH - padsH - 24, m.pad * 3 + 16, padsH };
        m.groups = { 24, m.pads.y - 68, LW - 48, 52 };
        m.lane = { 16, m.groups.y - 84, LW - 32, 60 };
        m.pats = { 16, m.lane.y - 64, LW - 32, 56 };
        m.preview = { 16, top, LW - 32, m.pats.y - 8 - top };
    }
    return m;
}
static Rectangle PadRect(const MainRects& m, int i) {   // only the group on screen has a place
    if (i / GPADS != g_group) return { -9999, -9999, 0, 0 };
    int k = i % GPADS; float g = 8;
    return { m.pads.x + (k % 3) * (m.pad + g), m.pads.y + (k / 3) * (m.pad + g), m.pad, m.pad };
}
static const Color kKoBody = { 198, 199, 194, 255 }, kKoKey = { 232, 232, 227, 255 }, kKoInk = { 38, 38, 40, 255 }, kKoOrange = { 255, 96, 32, 255 };
static MainRects g_main;
struct BarIndex { int mode = 0, rec = 3, layout = -1, mix = -1; };
static BarIndex g_bi;
static Texture2D g_logo{};

static float TouchVel(float force) { return g_phone.force ? std::clamp(0.3f + 0.75f * force, 0.3f, 1.0f) : 1.0f; }
static void TriggerPad(int i, bool down = true, float vel = 1, bool fromMidi = false) {
    if (i < 0 || i >= NPAD || (!g_pad[i].used && !g_koSound)) return;   // KO II sound: even an empty Pocket pad plays the KO II's
    std::lock_guard<std::mutex> l(g_eng.m);
    g_eng.live.push_back({ i, vel, down, false, fromMidi });
}
static void SetBars(int nb) {
    std::lock_guard<std::mutex> l(g_eng.m);
    int bars = g_eng.bars[g_eng.cur];
    int64_t oldL = g_eng.loopLen();
    g_eng.bars[g_eng.cur] = nb;
    auto& s = g_eng.seq();
    if (nb > bars) { size_t n = s.size(); for (int rep = 1; rep < nb / bars; rep++) for (size_t k = 0; k < n; k++) { Hit h = s[k]; h.pos += oldL * rep; s.push_back(h); } }
    else s.erase(std::remove_if(s.begin(), s.end(), [&](const Hit& h) { return h.pos >= g_eng.loopLen(); }), s.end());
    std::sort(s.begin(), s.end(), [](const Hit& a, const Hit& b) { return a.pos < b.pos; });
}
static void SetTempo(double nb) {
    std::lock_guard<std::mutex> l(g_eng.m);
    double k = g_eng.bpm / nb;   // positions are in samples: scale them
    g_eng.bpm = nb;
    for (auto& p : g_eng.pat) for (auto& h : p) { h.pos = (int64_t)(h.pos * k); h.len = (int64_t)(h.len * k); }
    g_eng.pos = (int64_t)(g_eng.pos * k);
}
static void PushPad(int i);
static void TempoChanged() { for (int i = 0; i < NPAD; i++) if (g_pad[i].used) PushPad(i); }   // stretched loops follow the tempo

// a bar along the border of r, clockwise from the top-left corner, frac of the way round
static void DrawPerimeter(Rectangle r, float frac, float th, Color col) {
    float sides[4] = { r.width, r.height, r.width, r.height }, total = 2 * (r.width + r.height), left = frac * total;
    for (int k = 0; k < 4 && left > 0; k++) {
        float d = std::min(left, sides[k]); left -= d;
        switch (k) {
        case 0: DrawRectangleRec({ r.x, r.y, d, th }, col); break;
        case 1: DrawRectangleRec({ r.x + r.width - th, r.y, th, d }, col); break;
        case 2: DrawRectangleRec({ r.x + r.width - d, r.y + r.height - th, d, th }, col); break;
        case 3: DrawRectangleRec({ r.x, r.y + r.height - d, th, d }, col); break;
        }
    }
}
static void DrawMain(LastHit* last, int64_t now) {
    bool playing, rec, metro, songMode; int quant, bars, cur, queued; double bpm; std::vector<int> chain; bool hasHits[NPAT];
    { std::lock_guard<std::mutex> l(g_eng.m); playing = g_eng.playing; rec = g_eng.recording; metro = g_eng.metro; quant = g_eng.quant; cur = g_eng.cur; queued = g_eng.queued; bars = g_eng.bars[cur]; bpm = g_eng.bpm; songMode = g_eng.songMode; chain = g_eng.chain; for (int i = 0; i < NPAT; i++) hasHits[i] = !g_eng.pat[i].empty(); }
    // ---- top bar
    // PLAY mode leaves out the pencil, the layout and the mix buttons
    std::vector<float> w = { 150, 72, 72, 72, 72, 130, 56, 110, 56, 150, 72, 72 };
    if (!g_playMode) { w.push_back(72); w.push_back(72); w.push_back(72); }
    w.push_back(72);
#if !defined(PLATFORM_WEB)
    w.push_back(90);   // FX
#endif
    w.push_back(150);
    g_main = MainLayout((int)w.size(), w);
    MainRects& M = g_main;
    ui::Box({ 0, 0, LW, M.bar.back().y + 84 }, ui::PANEL);
    DrawRectangle(0, (int)(M.bar.back().y + 84), (int)LW, 1, ui::BORDER);
    if (!g_logo.id) { Image im = LoadImageFromMemory(".png", kLogoPng, kLogoPngSize); if (im.data) { g_logo = LoadTextureFromImage(im); SetTextureFilter(g_logo, TEXTURE_FILTER_BILINEAR); UnloadImage(im); } }
    if (g_logo.id) DrawTexturePro(g_logo, { 0, 0, (float)g_logo.width, (float)g_logo.height }, { 12, M.bar[0].y, 72, 72 }, { 0, 0 }, 0, WHITE);
    {   // the logo opens PHONE (force, vibration, tilt, shake) and KO II / MIDI
        Rectangle lr = { 12, M.bar[0].y, 72, 72 };
        ui::Box({ lr.x + 46, lr.y + 46, 26, 26 }, Color{ 0, 0, 0, 200 });
        DrawIconCentered(IC_GEAR, { lr.x + 46, lr.y + 46, 26, 26 }, 1, ui::VALUE);
        if (Tapped(lr)) { g_phoneMenu = true; MidiIoStart(); }
    }
    if (g_pasteFrom >= 0) {   // PASTE banner
        Rectangle lb = { M.preview.x + 10, M.preview.y + 10, std::min(M.preview.width - 20, 620.0f), 60 };
        ui::Box(lb, Color{ 0, 0, 0, 220 }); DrawRectangleLinesEx(lb, 2, ui::ROSE);
        ui::Text(lb.x + 14, lb.y + 18, ui::Ellipsis("PASTE " + g_pad[g_pasteFrom].name + ": tap a pad", lb.width - 150), 20, ui::ROSE);
        if (IconButton({ lb.x + lb.width - 130, lb.y + 8, 120, 44 }, IC_CLOSE, false, ui::ROSE, "CANCEL")) g_pasteFrom = -1;
    }
    if (g_learn) {   // LEARN banner
        Rectangle lb = { M.preview.x + 10, M.preview.y + 10, std::min(M.preview.width - 20, 620.0f), 60 };
        ui::Box(lb, Color{ 0, 0, 0, 220 }); DrawRectangleLinesEx(lb, 2, ui::VALUE);
        ui::Text(lb.x + 14, lb.y + 18, g_learnPad < 0 ? "LEARN: tap a pad" : ("LEARN: hit a KO II pad for pad " + std::to_string(g_learnPad + 1)).c_str(), 20, ui::VALUE);
        if (IconButton({ lb.x + lb.width - 120, lb.y + 8, 110, 44 }, IC_CHECK, true, ui::VALUE, "DONE")) { g_learn = false; g_learnPad = -1; }
    }
    int b = 0;
    g_bi = BarIndex{};
    if (IconButton(M.bar[b++], g_playMode ? IC_PLAY : IC_EDIT, g_playMode, ui::VALUE, g_playMode ? "PLAY" : "EDIT")) {
        g_playMode = !g_playMode; g_editMode = g_layoutMode = g_mixMode = false; g_presses.clear();
        Toast(g_playMode ? "PLAY: tap the pads freely, nothing opens the editor" : "EDIT: pencil and loop corners are back");
        Dirty();
    }
    if (IconButton(M.bar[b++], IC_IMPORT, g_importMenu)) { g_importMenu = !g_importMenu; g_pickFor = -1; }
    if (IconButton(M.bar[b++], playing ? IC_STOP : IC_PLAY, playing)) {
        std::lock_guard<std::mutex> l(g_eng.m);
        g_eng.playing = !g_eng.playing; g_eng.recording = false; g_eng.pos = 0; g_eng.pass = 0; g_eng.chainPos = 0; g_eng.songEnded = false;
        if (g_eng.songMode && !g_eng.chain.empty()) g_eng.cur = g_eng.chain[0];
        if (!g_eng.playing) for (int i = 0; i < NPAD; i++) { g_eng.latched[i] = false; g_eng.looping[i] = false; g_eng.release(i, 0); }
    }
    {   // REC: a red circle
        Rectangle r = M.bar[b++];
        bool tap = IconButton(r, -1, rec, ui::DANGER);
        DrawCircle((int)(r.x + r.width / 2), (int)(r.y + r.height / 2), 16, rec ? ui::INK : ui::DANGER);
        if (tap) {
            std::lock_guard<std::mutex> l(g_eng.m);
            if (!g_eng.recording) { g_undo.push_back(g_eng.seq()); if (g_undo.size() > 30) g_undo.erase(g_undo.begin()); g_eng.recording = true; g_eng.songMode = false; if (!g_eng.playing) { g_eng.playing = true; g_eng.pos = 0; g_eng.pass = 0; } }
            else g_eng.recording = false;
            Dirty();
        }
    }
    if (IconButton(M.bar[b++], IC_BEAT, metro, ui::ACCENT2)) { std::lock_guard<std::mutex> l(g_eng.m); g_eng.metro = !g_eng.metro; Dirty(); }
    {
        const char* qn = quant == 0 ? "FREE" : quant == 2 ? "1/8" : "1/16";
        if (IconButton(M.bar[b++], IC_MAGNET, quant != 0, ui::ACCENT2, qn)) { std::lock_guard<std::mutex> l(g_eng.m); g_eng.quant = g_eng.quant == 4 ? 2 : g_eng.quant == 2 ? 0 : 4; Dirty(); }
    }
    {   // tempo
        Rectangle a = M.bar[b++], mid = M.bar[b++], c = M.bar[b++];
        if (IconButton(a, IC_MINUS, false)) { SetTempo(std::max(40.0, bpm - 5)); TempoChanged(); Dirty(); }
        ui::Box(mid, ui::BG); ui::BoxLine(mid, ui::LINE);
        char tb[16]; snprintf(tb, sizeof(tb), "%.0f", bpm);
        ui::Text(mid.x + (mid.width - ui::TextW(tb, 30)) / 2, mid.y + 10, tb, 30, ui::ROSE);
        ui::Text(mid.x + (mid.width - ui::TextW("BPM")) / 2, mid.y + 46, "BPM", 20, ui::DIM);
        if (IconButton(c, IC_PLUS, false)) { SetTempo(std::min(240.0, bpm + 5)); TempoChanged(); Dirty(); }
    }
    {
        char lb[16]; snprintf(lb, sizeof(lb), "%d BAR%s", bars, bars > 1 ? "S" : "");
        if (IconButton(M.bar[b++], IC_LOOP, false, ui::ACCENT, lb)) { SetBars(bars >= 8 ? 1 : bars * 2); Dirty(); }
    }
    if (IconButton(M.bar[b++], IC_UNDO, false, ui::ACCENT, nullptr, !g_undo.empty())) { std::lock_guard<std::mutex> l(g_eng.m); g_eng.seq() = g_undo.back(); g_undo.pop_back(); g_eng.recording = false; Dirty(); }
    if (IconButton(M.bar[b++], IC_TRASH, GetTime() < g_clearArm, ui::DANGER)) {
        if (GetTime() < g_clearArm) { std::lock_guard<std::mutex> l(g_eng.m); g_undo.push_back(g_eng.seq()); g_eng.seq().clear(); g_clearArm = 0; Toast("Pattern cleared (UNDO brings it back)"); Dirty(); }
        else { g_clearArm = GetTime() + 2; Toast("Tap again to clear this pattern"); }
    }
    if (!g_playMode) {
        if (IconButton(M.bar[b++], IC_EDIT, g_editMode, ui::VALUE)) { g_editMode = !g_editMode; g_layoutMode = false; if (g_editMode) Toast("Tap a pad to edit it"); }
        g_bi.layout = b;
        if (IconButton(M.bar[b++], IC_GRID, g_layoutMode, ui::VALUE)) { g_layoutMode = !g_layoutMode; g_editMode = false; g_view = 0; g_selBox = -1; }
        g_bi.mix = b;
        if (IconButton(M.bar[b++], IC_MUTE, g_mixMode, ui::DANGER)) { g_mixMode = !g_mixMode; g_editMode = false; g_layoutMode = false; if (g_mixMode) Toast("M = mute a pad, S = hear only the pads with S"); }
    }
    if (IconButton(M.bar[b++], g_view == 0 ? IC_FULL : IC_GRID, false)) { g_view ^= 1; g_layoutMode = false; Dirty(); }
#if !defined(PLATFORM_WEB)
    if (IconButton(M.bar[b++], IC_WAND, g_rackUser.on, ui::ROSE, "FX")) { g_screen = FX; g_layoutMode = g_editMode = g_mixMode = false; }
#endif
    if (g_take) {   // LIVE TAKE running: this button stops it
        Rectangle tr = M.bar[b++];
        bool blink = std::fmod(GetTime(), 1.0) < 0.6;
        if (IconButton(tr, IC_STOP, true, ui::DANGER, "STOP TAKE")) { TakeStop(); g_screen = EXPORT; }
        if (blink) DrawCircle((int)(tr.x + 14), (int)(tr.y + 14), 7, ui::INK);
    } else if (IconButton(M.bar[b++], IC_EXPORT, true, ui::VALUE, "VIDEO")) { g_screen = EXPORT; g_exp.done = false; }

    // ---- preview (and placing the boxes)
    Rectangle pa = M.preview;
    ui::Box(pa, ui::BG);
    int W, H; OutputSize(W, H);
    if (!g_view_rt.id || g_view_rt.texture.width != W || g_view_rt.texture.height != H) { if (g_view_rt.id) UnloadRenderTexture(g_view_rt); g_view_rt = LoadRenderTexture(W, H); SetTextureFilter(g_view_rt.texture, TEXTURE_FILTER_BILINEAR); }
    float layH = g_layoutMode ? 64 : 0;
    Rectangle pv = { pa.x, pa.y, pa.width, pa.height - layH };
    float k = std::min(pv.width / W, pv.height / H);
    Rectangle dst = { std::floor(pv.x + (pv.width - W * k) / 2), std::floor(pv.y + (pv.height - H * k) / 2), W * k, H * k };
    g_canvasDst = dst;
    DrawTexturePro(g_view_rt.texture, { 0, 0, (float)W, -(float)H }, dst, { 0, 0 }, 0, WHITE);
    DrawRectangleLinesEx(dst, 1, ui::BORDER);
    bool any = false; for (auto& p : g_pad) any |= p.used;
    if (!any) ui::TextCenter(pv, g_portrait ? "TAP + TO ADD CLIPS" : "TAP + OR A PAD TO ADD VIDEOS, GIFS OR SOUNDS", 20, ui::DIM);
    if (rec) ui::Text(dst.x + 12, dst.y + 10, "REC", 30, ui::DANGER);
    if (g_layoutMode) {
        auto toScreen = [&](const Box01& bx) { return Rectangle{ dst.x + bx.x * dst.width, dst.y + bx.y * dst.height, bx.w * dst.width, bx.h * dst.height }; };
        // the layer chosen in LAYERS is the only one the canvas moves (more control: the others stay put)
        bool locked = g_selBox >= 0 && g_pad[g_selBox].used && InVideoGroup(g_selBox, g_groupVideo ? g_group : -1);
        if (g_selBox >= 0 && !locked && g_bd.finger < 0) g_selBox = -1;   // another group: nothing chosen
        for (int kk = 0; kk < NPAD; kk++) {
            int i = g_order[kk];
            if (!g_pad[i].used || !InVideoGroup(i, g_groupVideo ? g_group : -1) || i == g_selBox) continue;
            Rectangle r = toScreen(BoxRef(i, cur));
            Color c = kPadColors[i]; if (locked) c.a = 90;   // the others: faint, they do not move
            DrawRectangleLinesEx(r, 2, c);
            ui::Box({ r.x, r.y, 30, 24 }, c);
            ui::Text(r.x + 4, r.y + 2, std::to_string(i + 1), 20, ui::INK);
        }
        if (locked) {   // the chosen one on top of the outlines, with its resize corner
            Rectangle r = toScreen(BoxRef(g_selBox, cur));
            DrawRectangleLinesEx(r, 4, WHITE);
            ui::Box({ r.x, r.y, 30, 24 }, WHITE);
            ui::Text(r.x + 4, r.y + 2, std::to_string(g_selBox + 1), 20, ui::INK);
            DrawRectangleRec({ r.x + r.width - 26, r.y + r.height - 26, 26, 26 }, WHITE);
        }
        // touch: a layer chosen = only it moves (anywhere on the canvas; its corner = resize); none chosen = the top box under the finger
        if (g_bd.finger < 0) {
            for (auto& t : g_tp) if (!WasDown(t.id) && CheckCollisionPointRec(t.p, dst) && !g_eaten) {
                int hit = -1; bool corner = false;
                if (locked) { Rectangle r = toScreen(BoxRef(g_selBox, cur)); hit = g_selBox; corner = CheckCollisionPointRec(t.p, { r.x + r.width - 40, r.y + r.height - 40, 56, 56 }); }
                for (int kk = NPAD - 1; kk >= 0 && hit < 0; kk--) { int i = g_order[kk]; if (g_pad[i].used && InVideoGroup(i, g_groupVideo ? g_group : -1) && CheckCollisionPointRec(t.p, toScreen(BoxRef(i, cur)))) hit = i; }
                if (hit >= 0) { g_selBox = hit; g_bd.finger = t.id; g_bd.a = t.p; g_bd.orig = BoxRef(hit, cur); g_bd.mode = corner ? 2 : 1; g_eaten = true; }
                break;
            }
        } else {
            const TouchPt* f = Finger(g_bd.finger);
            if (!f) {   // let go: only a box that really moved makes the layout "by hand"
                if (g_selBox >= 0) { Box01 b = BoxRef(g_selBox, cur); if (b.x != g_bd.orig.x || b.y != g_bd.orig.y || b.w != g_bd.orig.w || b.h != g_bd.orig.h) g_layoutCustom = true; }
                g_bd = BoxDrag(); Dirty();
            }
            else if (g_selBox >= 0) {
                Box01& bx = BoxRef(g_selBox, cur);
                // a second finger: pinch to scale
                if (g_bd.finger2 < 0) for (auto& t : g_tp) if (t.id != g_bd.finger && !WasDown(t.id)) { g_bd.finger2 = t.id; g_bd.mode = 3; g_bd.orig = bx; g_bd.dist0 = std::max(10.0f, std::hypot(t.p.x - f->p.x, t.p.y - f->p.y)); g_eaten = true; }
                const TouchPt* f2 = g_bd.finger2 >= 0 ? Finger(g_bd.finger2) : nullptr;
                float ddx = (f->p.x - g_bd.a.x) / dst.width, ddy = (f->p.y - g_bd.a.y) / dst.height;
                if (g_bd.mode == 3 && f2) {
                    float sc = std::hypot(f2->p.x - f->p.x, f2->p.y - f->p.y) / g_bd.dist0;
                    float cx = g_bd.orig.x + g_bd.orig.w / 2, cy = g_bd.orig.y + g_bd.orig.h / 2;
                    bx.w = std::clamp(g_bd.orig.w * sc, 0.05f, 1.5f); bx.h = std::clamp(g_bd.orig.h * sc, 0.05f, 1.5f);
                    bx.x = cx - bx.w / 2; bx.y = cy - bx.h / 2;
                } else if (g_bd.mode == 2) { bx.w = std::clamp(g_bd.orig.w + ddx, 0.05f, 1.5f); bx.h = std::clamp(g_bd.orig.h + ddy, 0.05f, 1.5f); }
                else if (g_bd.mode == 1) {
                    bx.x = g_bd.orig.x + ddx; bx.y = g_bd.orig.y + ddy;
                    // snap to the edges and the middle
                    for (float s : { 0.0f, 0.5f, 1.0f }) { if (std::fabs(bx.x - s) < 0.02f) bx.x = s; if (std::fabs(bx.x + bx.w - s) < 0.02f) bx.x = s - bx.w; if (std::fabs(bx.y - s) < 0.02f) bx.y = s; if (std::fabs(bx.y + bx.h - s) < 0.02f) bx.y = s - bx.h; }
                }
            }
        }
        // layout bar
        Rectangle lb = { pa.x, pa.y + pa.height - 58, pa.width, 56 };
        float bw = (lb.width - 5 * 8) / 6;
        int curL = g_groupVideo ? g_layoutG[g_group] : g_layout;
        std::string tn = std::string(g_groupVideo ? std::string(1, (char)('A' + g_group)) + ": " : std::string("LAYOUT: ")) + kLayoutNames[curL];
        if (IconButton({ lb.x, lb.y, bw * 2 + 8, lb.height }, IC_GRID, false, ui::ACCENT, tn.c_str())) ApplyLayout((curL + 1) % kLayouts);
        if (IconButton({ lb.x + (bw + 8) * 5, lb.y, bw, lb.height }, IC_SPLIT, g_groupVideo, ui::ROSE, "GROUPS")) {
            g_groupVideo = !g_groupVideo; g_selBox = -1;
            if (g_groupVideo) { int keep = g_group; for (int g = 0; g < NGROUP; g++) { g_group = g; ApplyLayout(g_layoutG[g]); } g_group = keep; Toast("VIDEO PER GROUP: each group A-D has its own layout; the video shows the group you play", 5); }
            else { ApplyLayout(g_layout); Toast("One layout for all 48 pads"); }
            Dirty();
        }
        if (IconButton({ lb.x + (bw + 8) * 2, lb.y, bw, lb.height }, IC_UP, false, ui::ACCENT, "TO FRONT", g_selBox >= 0)) {
            int at = 0; for (int kk = 0; kk < NPAD; kk++) if (g_order[kk] == g_selBox) at = kk;
            for (int kk = at; kk < NPAD - 1; kk++) g_order[kk] = g_order[kk + 1];
            g_order[NPAD - 1] = g_selBox; Dirty();
        }
        if (IconButton({ lb.x + (bw + 8) * 3, lb.y, bw, lb.height }, IC_FULL, false, ui::ACCENT, "FULL", g_selBox >= 0)) { BoxRef(g_selBox, cur) = { 0, 0, 1, 1 }; g_layoutCustom = true; Dirty(); }
        if (IconButton({ lb.x + (bw + 8) * 4, lb.y, bw, lb.height }, IC_SPLIT, g_scenes, ui::ROSE, "PATTERNS")) {
            g_scenes = !g_scenes;
            if (g_scenes) { for (auto& sc : g_scene) for (int i = 0; i < NPAD; i++) sc[i] = g_pad[i].look.box; Toast("Each pattern (A-H) now has its own boxes"); }
            else Toast("One layout for every pattern");
            Dirty();
        }
    }

    // ---- patterns A-H and the song
    {
        Rectangle pr = M.pats;
        float bw = (pr.width - 9 * 6) / 10;
        for (int i = 0; i < NPAT; i++) {
            Rectangle r = { pr.x + i * (bw + 6), pr.y, bw, pr.height };
            char nm[2] = { (char)('A' + i), 0 };
            bool on = i == cur;
            if (IconButton(r, -1, on, queued == i ? ui::VALUE : ui::ACCENT, nm)) {
                std::lock_guard<std::mutex> l(g_eng.m);
                if (g_eng.songMode) g_eng.chain.push_back(i);
                else if (g_eng.playing && i != g_eng.cur) g_eng.queued = i;   // changes at the end of the loop
                else { g_eng.cur = i; g_eng.queued = -1; }
                Dirty();
            }
            if (queued == i) DrawRectangleLinesEx(r, 3, ui::VALUE);
            if (hasHits[i]) DrawCircle((int)(r.x + r.width - 10), (int)(r.y + 10), 5, on ? ui::INK : ui::ACCENT);
        }
        Rectangle cp = { pr.x + 8 * (bw + 6), pr.y, bw, pr.height }, sg = { pr.x + 9 * (bw + 6), pr.y, bw, pr.height };
        if (IconButton(cp, IC_COPY, false, ui::ACCENT, nullptr)) {   // copy this pattern into the next empty one
            std::lock_guard<std::mutex> l(g_eng.m);
            int to = -1; for (int i = 1; i < NPAT; i++) { int c = (g_eng.cur + i) % NPAT; if (g_eng.pat[c].empty()) { to = c; break; } }
            if (to >= 0) { g_eng.pat[to] = g_eng.seq(); g_eng.bars[to] = g_eng.bars[g_eng.cur]; for (auto& h : g_eng.pat[to]) h.skipPass = NOSKIP; g_eng.cur = to; Toast(std::string("Copied to ") + (char)('A' + to)); Dirty(); }
            else Toast("No empty pattern left");
        }
        if (IconButton(sg, IC_SONG, songMode, ui::ROSE, "SONG")) {
            std::lock_guard<std::mutex> l(g_eng.m);
            if (!g_eng.songMode) { g_eng.songMode = true; g_eng.recording = false; Toast(g_eng.chain.empty() ? "SONG: tap patterns to line them up, SONG again to finish" : "SONG: tap patterns to add more"); }
            else g_eng.songMode = false;
            Dirty();
        }
    }
    // ---- the loop strip (or the song chain)
    Rectangle lane = M.lane;
    ui::Box(lane, ui::PANEL);
    if (songMode) {
        float x = lane.x + 8;
        int cp; { std::lock_guard<std::mutex> l(g_eng.m); cp = g_eng.chainPos; }
        ui::Text(x, lane.y + 20, chain.empty() ? "SONG: tap A-H in order" : "SONG:", 20, ui::ROSE);
        x += ui::TextW("SONG: ") + 8;
        for (size_t i = 0; i < chain.size() && x < lane.x + lane.width - 120; i++) {
            Rectangle r = { x, lane.y + 10, 36, 40 };
            ui::Box(r, (int)i == cp && playing ? ui::VALUE : ui::FIELD);
            char nm[2] = { (char)('A' + chain[i]), 0 };
            ui::TextCenter(r, nm, 20, (int)i == cp && playing ? ui::INK : ui::TEXT);
            x += 40;
        }
        if (!chain.empty() && IconButton({ lane.x + lane.width - 110, lane.y + 6, 100, 48 }, IC_UNDO, false, ui::ACCENT, nullptr)) { std::lock_guard<std::mutex> l(g_eng.m); g_eng.chain.pop_back(); Dirty(); }
    } else {
        std::lock_guard<std::mutex> l(g_eng.m);
        double L = (double)g_eng.loopLen();
        int bt = g_eng.beats * g_eng.bars[g_eng.cur];
        for (int bb = 0; bb <= bt; bb++) { float bx = lane.x + lane.width * bb / bt; DrawRectangle((int)bx, (int)lane.y, 1, (int)lane.height, bb % g_eng.beats == 0 ? ui::BORDER : ui::LINE); }
        for (auto& h : g_eng.seq()) {
            float hx = lane.x + (float)(h.pos / L) * lane.width, hy = lane.y + 3 + h.pad * (lane.height - 6) / NPAD;
            float hw = h.len > 0 ? std::max(4.0f, (float)(h.len / L) * lane.width) : 4;
            if (hx + hw > lane.x + lane.width) { float rest = hx + hw - (lane.x + lane.width); hw = lane.x + lane.width - hx; DrawRectangle((int)lane.x, (int)(lane.y + 3 + h.pad * (lane.height - 6) / NPAD), (int)rest, std::max(3, (int)((lane.height - 6) / NPAD)), kPadColors[h.pad]); }   // a loop that goes past the end continues at the start
            DrawRectangle((int)hx, (int)hy, (int)hw, std::max(3, (int)((lane.height - 6) / NPAD)), kPadColors[h.pad]);
        }
        if (g_eng.playing) DrawRectangle((int)(lane.x + g_eng.pos / L * lane.width), (int)lane.y, 2, (int)lane.height, ui::VALUE);
    }
    DrawRectangleLinesEx(lane, 1, ui::LINE);

    // ---- the body of the KO II: groups A-D, the sound switch
    {
        ui::Box({ M.groups.x - 12, M.groups.y - 10, std::max(M.groups.width, M.pads.width) + 24, M.pads.y + M.pads.height - M.groups.y + 22 }, kKoBody);
        float gw = (M.groups.width - 8 * 4) / 7;   // 4 groups + the switch (3 wide)
        for (int g = 0; g < NGROUP; g++) {
            Rectangle r = { M.groups.x + g * (gw + 8), M.groups.y, gw, M.groups.height };
            bool on = g_group == g, any = false;
            for (int k = 0; k < GPADS; k++) any |= g_pad[g * GPADS + k].used;
            ui::Box(r, on ? kKoOrange : Color{ 58, 58, 62, 255 });
            char nm[2] = { (char)('A' + g), 0 };
            ui::TextCenter(r, nm, 30, on ? kKoInk : WHITE);
            if (any) DrawCircle((int)(r.x + r.width - 10), (int)(r.y + 10), 4, on ? kKoInk : kKoOrange);
            if (Tapped(r)) SetGroup(g, true);
        }
        Rectangle sw = { M.groups.x + 4 * (gw + 8), M.groups.y, M.groups.width - 4 * (gw + 8), M.groups.height };
        ui::Box(sw, Color{ 30, 30, 32, 255 });
        Rectangle sa = { sw.x + 3, sw.y + 3, sw.width / 2 - 4, sw.height - 6 }, sb = { sw.x + sw.width / 2 + 1, sw.y + 3, sw.width / 2 - 4, sw.height - 6 };
        ui::Box(g_koSound ? sb : sa, kKoOrange);
        ui::TextCenter(sa, "POCKET", 20, g_koSound ? WHITE : kKoInk);
        ui::TextCenter(sb, "KO II", 20, g_koSound ? kKoInk : WHITE);
        if (Tapped(sw)) {
            g_koSound = !g_koSound; Dirty();
            if (g_koSound) Toast(Ko2Present() ? "KO II SOUND: the pads play the KO II's sounds (Pocket shows the video)" : "KO II SOUND: connect the KO II (USB)", 5);
            else Toast("POCKET SOUND: the KO II plays Pocket. Turn its volume down: it cannot be muted by MIDI", 6);
        }
    }
    // ---- pads
    bool latched[NPAD], looping[NPAD];
    { std::lock_guard<std::mutex> l(g_eng.m); for (int i = 0; i < NPAD; i++) { latched[i] = g_eng.latched[i]; looping[i] = g_eng.looping[i]; } }
    auto editCorner = [&](Rectangle r) { return Rectangle{ r.x + r.width - 48, r.y, 48, 48 }; };
    auto loopCorner = [&](Rectangle r) { return Rectangle{ r.x + r.width - 48, r.y + r.height - 48, 48, 48 }; };
    auto openEditor = [&](int i) { g_edit = i; g_tab = 0; g_editScroll = 0; g_screen = EDIT; LoadScrub(i); };
    for (int i = 0; i < NPAD; i++) {
        Rectangle r = PadRect(M, i);
        Pad& p = g_pad[i];
        Color c = kPadColors[i];
        double age = HitAge(last[i], now);
        bool sounding = last[i].clock >= 0 && now < last[i].end && last[i].clock <= now;
        bool hot = (age < 0.15 && sounding) || Held(r) || latched[i] || looping[i];
        if (r.x < -1000 || g_layoutMode) continue;   // another group (or the LAYERS list is there)
        ui::Box(r, hot ? Color{ (unsigned char)(c.r / 2), (unsigned char)(c.g / 2), (unsigned char)(c.b / 2), 255 } : p.used ? ui::PANEL2 : kKoKey);
        if (p.used && p.fn > 0) DrawPadPicture(p, PadFrame(i, last[i], sounding ? age : 0), { r.x + 4, r.y + 4, r.width - 8, r.height - 8 }, Color{ 255, 255, 255, (unsigned char)(hot ? 255 : 170) });
        else if (p.used) DrawIconCentered(IC_SONG, r, 4, c);
        else ui::TextCenter(r, kKoLabel[i % GPADS], 40, hot ? WHITE : kKoInk);   // an empty key: its KO II label
        if (g_koSym[i] > 0) {   // what this KO II pad plays (READ / SEND / BRING)
            Rectangle kb = { r.x + 4, r.y + r.height - (p.used ? 52 : 30), r.width - 8, 24 };
            ui::Box(kb, Color{ 255, 96, 32, 200 });
            ui::Text(kb.x + 4, kb.y + 2, ui::Ellipsis("KO " + std::to_string(g_koSym[i]) + (g_koName[i].empty() ? "" : " " + g_koName[i]), kb.width - 8), 20, kKoInk);
        }
        if (p.used) {   // its KO II key, next to the note
            float lx = r.x + (p.full ? ui::TextW(NoteName(p.root + p.tune)) + 14 : 0);
            Rectangle lb = { lx, r.y, 24, 24 }; ui::Box(lb, kKoKey); ui::TextCenter(lb, kKoLabel[i % GPADS], 20, kKoInk);
        }
        if (p.loading) { DrawRectangleRec(r, Color{ 0, 0, 0, 150 }); ui::TextCenter(r, "...", 30, ui::TEXT); }
        if (p.used) {
            ui::Box({ r.x, r.y + r.height - 26, r.width, 26 }, Color{ 0, 0, 0, 170 });
            ui::Text(r.x + 6, r.y + r.height - 23, ui::Ellipsis(p.name, r.width - 60), 20, ui::TEXT);
            if (p.full) {
                std::string nn = NoteName(p.root + p.tune);
                ui::Box({ r.x, r.y, ui::TextW(nn) + 10, 24 }, c);
                ui::Text(r.x + 5, r.y + 2, nn, 20, ui::INK);
            }
            if (p.snd.mode == PM_LOOP && g_playMode) {   // PLAY: a clear LOOP sign
                Rectangle lb = { r.x + r.width - 50, r.y + 4, 46, 46 };
                ui::Box(lb, looping[i] ? ui::VALUE : Color{ 0, 0, 0, 200 });
                DrawRectangleLinesEx(lb, 2, looping[i] ? ui::INK : ui::VALUE);
                DrawIconCentered(IC_LOOP, lb, 2, looping[i] ? ui::INK : ui::VALUE);
            } else if (p.snd.mode != PM_ONESHOT) {
                int ic = p.snd.mode == PM_HOLD ? IC_ARROW : p.snd.mode == PM_LOOP ? IC_LOOP : IC_PLAY;
                float ix = g_playMode ? r.x + r.width - 34 : r.x + r.width - 78;
                DrawIcon(ic, ix, r.y + 6, 2, latched[i] || looping[i] ? ui::VALUE : ui::TEXT);
            }
            if (p.snd.mute || p.snd.solo) { ui::Box({ r.x, r.y + 26, 30, 26 }, p.snd.mute ? ui::DANGER : ui::VALUE); ui::Text(r.x + 8, r.y + 29, p.snd.mute ? "M" : "S", 20, ui::INK); }
            if (!g_mixMode && !g_playMode) {
                // corner buttons: EDIT (cut) and LOOP (video + sound repeat until tapped again)
                Rectangle ec = editCorner(r), lc = loopCorner(r);
                ui::Box({ ec.x + 6, ec.y + 6, ec.width - 10, ec.height - 10 }, Color{ 0, 0, 0, 190 });
                DrawIconCentered(IC_EDIT, { ec.x + 3, ec.y + 3, ec.width - 4, ec.height - 4 }, 2, ui::VALUE);
                ui::Box({ lc.x + 6, lc.y + 6, lc.width - 10, lc.height - 10 }, looping[i] ? ui::VALUE : Color{ 0, 0, 0, 190 });
                DrawIconCentered(IC_LOOP, { lc.x + 3, lc.y + 3, lc.width - 4, lc.height - 4 }, 2, looping[i] ? ui::INK : ui::TEXT);
            }
        }
        if (g_mixMode && p.used) {
            Rectangle mr = { r.x + 6, r.y + r.height / 2 - 44, r.width / 2 - 9, 60 }, sr = { r.x + r.width / 2 + 3, mr.y, r.width / 2 - 9, 60 };
            if (IconButton(mr, -1, p.snd.mute, ui::DANGER, "M")) { p.snd.mute = !p.snd.mute; PushPad(i); Dirty(); }
            if (IconButton(sr, -1, p.snd.solo, ui::VALUE, "S")) { p.snd.solo = !p.snd.solo; PushPad(i); Dirty(); }
        }
        if (g_editMode && p.used) DrawIcon(IC_EDIT, r.x + r.width / 2 - 18, r.y + r.height / 2 - 18, 3, ui::VALUE);
        DrawRectangleLinesEx(r, hot ? 4 : 2, p.used ? c : Color{ 150, 150, 146, 255 });
        if (looping[i] && last[i].period > 0) {   // where the loop is: a bar that goes round the pad
            double age = HitAge(last[i], now), per = last[i].period / (double)PSR;
            DrawPerimeter(r, (float)std::clamp(age / per, 0.0, 1.0), 6, ui::VALUE);
        }
    }
    if (g_layoutMode) DrawLayers(M, cur);   // the layout screen: the LAYERS list where the pads are
    // fingers on pads: the corner buttons, play on touch (stop on release for HOLD pads), edit on a long press
    for (auto& t : g_tp) {
        if (WasDown(t.id) || g_eaten || g_mixMode || g_layoutMode) continue;
        for (int i = 0; i < NPAD; i++) if (CheckCollisionPointRec(t.p, PadRect(M, i))) {
            Rectangle r = PadRect(M, i);
            if (g_pasteFrom >= 0) {   // PASTE: an empty pad at once, a used one with a second tap
                if (i == g_pasteFrom) { g_eaten = true; break; }
                if (g_pad[i].used && !Ko2Armed(-100 - i)) { Ko2Arm(-100 - i); Toast("Tap again: pad " + std::string(1, (char)('A' + i / GPADS)) + kKoLabel[i % GPADS] + " gets the copy"); }
                else { PastePad(g_pasteFrom, i); Ko2Arm(-99); g_pasteFrom = -1; }   // once
                g_eaten = true; break;
            }
            if (g_playMode) { if (g_learn) g_learnPad = i; if (g_pad[i].used) { TriggerPad(i, true, TouchVel(t.force)); if (g_phone.vibrate) Vibrate(12); } g_presses.push_back({ t.id, i, GetTime(), t.p, true }); break; }   // PLAY: the whole pad plays, nothing else
            if (g_pad[i].used && CheckCollisionPointRec(t.p, editCorner(r))) { openEditor(i); g_eaten = true; break; }
            if (g_pad[i].used && CheckCollisionPointRec(t.p, loopCorner(r))) { std::lock_guard<std::mutex> l(g_eng.m); g_eng.live.push_back({ i, 1, true, true }); g_eaten = true; break; }
            if (g_editMode) { if (g_pad[i].used) openEditor(i); else { g_pickFor = i; g_importMenu = true; } break; }
            if (g_learn) g_learnPad = i;
            if (g_pad[i].used) { TriggerPad(i, true, TouchVel(t.force)); if (g_phone.vibrate) Vibrate(12); }
            g_presses.push_back({ t.id, i, GetTime(), t.p, false });
        }
    }
    for (auto& pp : g_presses) {
        const TouchPt* f = Finger(pp.finger);
        if (!f) {
            if (g_pad[pp.pad].used || g_koSound) TriggerPad(pp.pad, false);   // finger up (HOLD pads stop; the KO II gets its note off)
            if (!pp.done && !g_playMode && !g_pad[pp.pad].used && GetTime() - pp.t < 0.5) { g_pickFor = pp.pad; g_importMenu = true; }
            pp.done = true; pp.finger = -999; continue;
        }
        if (std::fabs(f->p.x - pp.at.x) + std::fabs(f->p.y - pp.at.y) > 40) pp.done = true;
        if (!pp.done && !g_playMode && GetTime() - pp.t > 0.6 && g_pad[pp.pad].used && g_pad[pp.pad].snd.mode != PM_HOLD) { pp.done = true; openEditor(pp.pad); }
    }
    g_presses.erase(std::remove_if(g_presses.begin(), g_presses.end(), [](const PadPress& p) { return p.finger == -999; }), g_presses.end());
}

// ---- import menu: files, camera, microphone
static void DrawImportMenu() {
    DrawRectangle(0, 0, (int)LW, (int)LH, Color{ 0, 0, 0, 170 });
#if defined(PLATFORM_WEB)
    float w = std::min(LW - 40, 900.0f), h = 560;
#else
    float w = std::min(LW - 40, 900.0f), h = std::min(LH - 20, 680.0f);
#endif
    Rectangle r = { (LW - w) / 2, (LH - h) / 2, w, h };
    ui::Box(r, ui::PANEL); ui::BoxLine(r, ui::ACCENT, 0, 2);
    std::string t = g_pickFor >= 0 ? "ADD TO PAD " + std::to_string(g_pickFor + 1) : "ADD CLIPS";
    ui::Text(r.x + 20, r.y + 18, t, 30, ui::TEXT);
    float bw = (w - 40 - 24) / 3, by = r.y + 80;
    if (IconButton({ r.x + 20, by, bw, 180 }, IC_OPEN, false, ui::ACCENT, "FILES")) { g_importMenu = false; PickMedia(); }
    if (IconButton({ r.x + 32 + bw, by, bw, 180 }, IC_FILM, false, ui::ACCENT, "CAMERA")) { g_importMenu = false; CaptureVideo(); }
    if (IconButton({ r.x + 44 + bw * 2, by, bw, 180 }, IC_MIC, false, ui::ACCENT, "MICROPHONE")) { g_importMenu = false; StartMic(); }
    ui::Text(r.x + 20, by + 196, "Files: videos, GIFs, images, sounds. Camera: record now.", 20, ui::DIM);
#if defined(PLATFORM_WEB)
    {
        float hb = (w - 40 - 12) / 2, y2 = by + 236;
        if (IconButton({ r.x + 20, y2, hb, 160 }, IC_PLAY, false, ui::ROSE, "YOUTUBE")) { g_importMenu = false; OpenYouTube(); }
        if (IconButton({ r.x + 32 + hb, y2, hb, 160 }, IC_STAR, false, ui::ACCENT2, "RANDOM")) { g_importMenu = false; RandomClip(); }
        ui::Text(r.x + 20, y2 + 172, "YouTube: grab a piece. Random: a free clip.", 20, ui::DIM);
    }
#else
    {
        float hb = (w - 40 - 12) / 2, y2 = by + 236;
        if (IconButton({ r.x + 20, y2, hb, 110 }, IC_EYE, false, ui::ROSE, "LIVE CAMERA")) { g_importMenu = false; int t = g_pickFor; g_pickFor = -1; AddCameraPad(t, false); }
        if (IconButton({ r.x + 32 + hb, y2, hb, 110 }, IC_FULL, false, ui::ACCENT2, "GRAB ANOTHER APP")) { g_importMenu = false; GrabApp(); }
        y2 += 122;
#if defined(PLATFORM_ANDROID)
        if (IconButton({ r.x + 20, y2, hb, 110 }, IC_PLAY, false, ui::ROSE, "YOUTUBE")) { g_importMenu = false; g_ytOn = true; }
        if (IconButton({ r.x + 32 + hb, y2, hb, 110 }, IC_STAR, g_netBusy, ui::ACCENT2, g_netBusy ? "LOOKING..." : "RANDOM (ARCHIVE)")) { g_importMenu = false; g_pickFor = -1; RandomArchive(); }
        ui::Text(r.x + 20, y2 + 122, "YouTube: play it in Pocket and grab it. Random: a free clip.", 20, ui::DIM);
#else
        if (IconButton({ r.x + 20, y2, hb, 110 }, IC_PLAY, false, ui::ROSE, "YOUTUBE")) { g_importMenu = false; g_ytOn = true; }
        if (IconButton({ r.x + 32 + hb, y2, hb, 110 }, IC_STAR, g_netBusy, ui::ACCENT2, g_netBusy ? "LOOKING..." : "RANDOM (ARCHIVE)")) { g_importMenu = false; g_pickFor = -1; RandomArchive(); }
        ui::Text(r.x + 20, y2 + 122, "YouTube: download a piece. Random: a free clip. (Drag files here too)", 20, ui::DIM);
#endif
    }
#endif
    if (IconButton({ r.x + w - 170, r.y + 10, 150, 56 }, IC_CLOSE, false, ui::ACCENT, "CLOSE")) { g_importMenu = false; g_pickFor = -1; }
    if (!g_eaten) for (auto& t : g_tp) if (!WasDown(t.id) && !CheckCollisionPointRec(t.p, r)) { g_importMenu = false; g_eaten = true; }
    g_eaten = true;   // nothing under the menu reacts
}
static void DrawMicOverlay() {
    DrawRectangle(0, 0, (int)LW, (int)LH, Color{ 0, 0, 0, 190 });
    Rectangle r = { (LW - 600) / 2, (LH - 300) / 2, 600, 300 };
    ui::Box(r, ui::PANEL); ui::BoxLine(r, ui::DANGER, 0, 2);
    bool blink = std::fmod(GetTime(), 1.0) < 0.6;
    DrawCircle((int)(r.x + 60), (int)(r.y + 60), 22, blink ? ui::DANGER : Color{ 120, 40, 40, 255 });
    char tb[32]; snprintf(tb, sizeof(tb), "RECORDING  %.1fs", GetTime() - g_micStart);
    ui::Text(r.x + 100, r.y + 45, tb, 30, ui::TEXT);
    if (IconButton({ r.x + 150, r.y + 150, 300, 100 }, IC_STOP, true, ui::DANGER, "STOP")) StopMic();
    g_eaten = true;
}

// ---- pad editor
static const char* kTabs[4] = { "SOUND", "AUDIO FX", "LOOK", "KEY & SHAPE" };
static void DrawEditPreview(Pad& p, Rectangle pic, LastHit& lh, int64_t now) {
    ui::Box(pic, ui::BG);
    // while trimming: the frame where the handle is, from the whole clip
    if (g_tab == 0 && g_dragT >= 0 && p.sn > 0) {
        Texture2D& t = ScrubTexture(p, g_dragT);
        float k = std::min(pic.width / t.width, pic.height / t.height);
        DrawTexturePro(t, { 0, 0, (float)t.width, (float)t.height }, { pic.x + (pic.width - t.width * k) / 2, pic.y + (pic.height - t.height * k) / 2, t.width * k, t.height * k }, { 0, 0 }, 0, WHITE);
        char b[32]; snprintf(b, sizeof(b), "%.2fs", g_dragT);
        ui::Box({ pic.x + 6, pic.y + 6, ui::TextW(b) + 12, 26 }, Color{ 0, 0, 0, 180 }); ui::Text(pic.x + 12, pic.y + 9, b, 20, ui::VALUE);
    } else if (p.fn > 0) {
        // the pad with its look, as in the video (a checkerboard shows what is removed)
        static RenderTexture2D rt{};
        int W = 640, H = (int)(640 * pic.height / pic.width);
        if (!rt.id || rt.texture.width != W || rt.texture.height != H) { if (rt.id) UnloadRenderTexture(rt); rt = LoadRenderTexture(W, H); }
        BeginTextureMode(rt);
        ClearBackground(Color{ 40, 40, 48, 255 });
        for (int y = 0; y < H; y += 32) for (int x = 0; x < W; x += 32) if (((x + y) / 32) & 1) DrawRectangle(x, y, 32, 32, Color{ 60, 60, 70, 255 });
        PadLook L = p.look; if (g_tab == 3) L.fit = 1;
        PadMoment m = MomentOf(g_edit, lh, now);
        if (!m.playing) { m.age = 0; }
        DrawLook(L, m, { 0, 0, (float)W, (float)H }, H, kPadColors[g_edit], true);
        EndTextureMode();
        BeginMode2D(g_cam);
        DrawTexturePro(rt.texture, { 0, 0, (float)W, -(float)H }, pic, { 0, 0 }, 0, WHITE);
        // pick the key color: tap on the picture (shown whole in this tab)
        if (g_tab == 3 && g_pickColor) {
            ui::Text(pic.x + 10, pic.y + 10, "TAP THE COLOR TO REMOVE", 20, ui::VALUE);
            for (auto& t : g_tp) if (!WasDown(t.id) && CheckCollisionPointRec(t.p, pic)) {
                float kk = std::min(pic.width / p.fw, pic.height / p.fh);
                float ix = (t.p.x - (pic.x + (pic.width - p.fw * kk) / 2)) / kk, iy = (t.p.y - (pic.y + (pic.height - p.fh * kk) / 2)) / kk;
                if (ix >= 0 && iy >= 0 && ix < p.fw && iy < p.fh) {
                    const uint8_t* px = &p.frames[((size_t)(int)iy * p.fw + (int)ix) * 3];
                    p.look.keyColor = { px[0], px[1], px[2], 255 }; p.look.chroma = true; g_pickColor = false; Dirty();
                }
                g_eaten = true;
            }
        }
    } else DrawIconCentered(IC_SONG, pic, 5, kPadColors[g_edit]);
    DrawRectangleLinesEx(pic, 2, kPadColors[g_edit]);
}

static void DrawEdit(LastHit* last, int64_t now) {
    Pad& p = g_pad[g_edit];
    ui::Box({ 0, 0, LW, LH }, ui::PANEL);
    ui::Text(24, 22, ui::Ellipsis(ui::Upper("Pad " + std::to_string(g_edit + 1) + "  " + p.name), LW - 260), 30, ui::TEXT);
    if (IconButton({ LW - 170, 10, 158, 66 }, IC_CHECK, true, ui::ACCENT, "DONE")) {
        g_screen = MAIN; g_pickColor = false;
        ReloadFrames(g_edit); PushPad(g_edit); Dirty();
        p.scrub.clear(); p.scrub.shrink_to_fit(); p.sn = 0; if (p.scrubTex.id) { UnloadTexture(p.scrubTex); p.scrubTex.id = 0; }
        return;
    }
    // areas
    Rectangle pic, tabs, ctrl;
    if (!g_portrait) {
        pic = { 16, 96, 600, 338 };
        tabs = { 640, 90, LW - 656, 60 };
        ctrl = { 640, 160, LW - 656, LH - 176 };
    } else {
        pic = { 16, 90, LW - 32, (LW - 32) * 9 / 16 };
        tabs = { 16, pic.y + pic.height + 10, LW - 32, 60 };
        ctrl = { 16, tabs.y + 70, LW - 32, LH - (tabs.y + 70) - 16 };
    }
    float tw = (tabs.width - 3 * 6) / 4;
    for (int i = 0; i < 4; i++) if (IconButton({ tabs.x + i * (tw + 6), tabs.y, tw, tabs.height }, -1, g_tab == i, ui::VALUE, kTabs[i])) { g_tab = i; g_editScroll = 0; g_pickColor = false; }
    DrawEditPreview(p, pic, last[g_edit], now);
    if (!g_portrait) {   // under the picture: test it
        if (IconButton({ 16, pic.y + pic.height + 12, 290, 70 }, IC_PLAY, false, ui::ACCENT, "TEST")) { PushPad(g_edit); TriggerPad(g_edit, true); }
        if (IconButton({ 326, pic.y + pic.height + 12, 290, 70 }, IC_STOP, false, ui::ACCENT, "STOP")) TriggerPad(g_edit, false), [&] { std::lock_guard<std::mutex> l(g_eng.m); g_eng.release(g_edit, 0); g_eng.latched[g_edit] = false; }();
        const char* help[4] = { "Drag the green / red handles to cut.", "Effects of this pad's sound.", "The YTPMV look of this pad.", "Remove a color or the dark / light parts." };
        ui::Text(16, pic.y + pic.height + 100, help[g_tab], 20, ui::DIM);
    }
    BeginScissorMode((int)(ctrl.x * g_scale + g_off.x), (int)(ctrl.y * g_scale + g_off.y), (int)(ctrl.width * g_scale), (int)(ctrl.height * g_scale));
    int cols = ctrl.width > 700 ? 2 : 1;
    Flow F(ctrl, &g_editScroll, cols);
    bool ch = false;
    auto padSet = [&]() { PushPad(g_edit); Dirty(); };
    if (g_tab == 0) {
        // ---- trim: waveform + strip of pictures, handles
        Rectangle wv = F.wide(200);
        ui::Box(wv, ui::BG);
        double dur = p.full ? p.full->frames / (double)PSR : std::max(0.1, p.mi.dur);
        double va = 0, vb = dur;
        if (g_editZoom) { double pd = std::max(0.15, (p.out - p.in) * 0.4); va = std::max(0.0, p.in - pd); vb = std::min(dur, p.out + pd); }
        auto tx = [&](double t) { return wv.x + (float)((t - va) / (vb - va)) * wv.width; };
        auto xt = [&](float x) { return va + (x - wv.x) / wv.width * (vb - va); };
        if (p.sn > 0) {   // the pictures along the clip, under the wave
            float th = 70, twd = th * p.sw / std::max(1, p.sh);
            for (float x = wv.x; x < wv.x + wv.width; x += twd) {
                Texture2D& t = ScrubTexture(p, xt(x + twd / 2));
                DrawTexturePro(t, { 0, 0, (float)t.width, (float)t.height }, { x, wv.y + wv.height - th, std::min(twd, wv.x + wv.width - x), th }, { 0, 0 }, 0, Color{ 255, 255, 255, 150 });
            }
        } else if (p.scrubLoading) ui::Text(wv.x + 8, wv.y + wv.height - 26, "loading the pictures...", 20, ui::DIM);
        if (p.full) {
            const AudioBuf& a = *p.full;
            float mid = wv.y + (wv.height - 70) / 2;
            for (int x = 0; x < (int)wv.width; x++) {
                int64_t s0 = (int64_t)(xt(wv.x + x) * PSR), s1 = (int64_t)(xt(wv.x + x + 1) * PSR);
                float mm = 0;
                for (int64_t s = std::max<int64_t>(0, s0); s < std::min(a.frames, s1); s += 4) mm = std::max(mm, std::fabs(a.d[s * 2]));
                float hh = std::min(1.0f, mm) * ((wv.height - 70) / 2 - 4);
                DrawRectangle((int)wv.x + x, (int)(mid - hh), 1, std::max(1, (int)(hh * 2)), ui::ACCENT);
            }
        }
        float xi = tx(p.in), xo = tx(p.out);
        DrawRectangleRec({ wv.x, wv.y, std::max(0.0f, xi - wv.x), wv.height }, Color{ 0, 0, 0, 170 });
        DrawRectangleRec({ xo, wv.y, std::max(0.0f, wv.x + wv.width - xo), wv.height }, Color{ 0, 0, 0, 170 });
        DrawRectangleRec({ xi - 4, wv.y, 8, wv.height }, ui::ACCENT);
        DrawRectangleRec({ xo - 4, wv.y, 8, wv.height }, ui::DANGER);
        DrawRectangleLinesEx(wv, 1, ui::BORDER);
        Rectangle grips = F.wide(44);
        DrawRectangleRec({ xi - 26, grips.y, 52, 40 }, ui::ACCENT);
        DrawRectangleRec({ xo - 26, grips.y, 52, 40 }, ui::DANGER);
        char lb[96]; snprintf(lb, sizeof(lb), "%.2fs - %.2fs  (%.2fs)", p.in, p.out, p.out - p.in);
        ui::Text(grips.x + std::min(xo + 40, grips.x + grips.width - ui::TextW(lb)) - grips.x, grips.y + 10, lb, 20, ui::VALUE);
        if (g_dragHandle < 0 && !g_eaten) {
            for (auto& t : g_tp) if (!WasDown(t.id) && t.p.y > wv.y && t.p.y < grips.y + grips.height) {
                float di = std::fabs(t.p.x - xi), dO = std::fabs(t.p.x - xo);
                if (std::min(di, dO) < 56) { g_dragHandle = dO < di ? 1 : 0; g_dragFinger = t.id; g_eaten = true; }
            }
        }
        if (g_dragHandle >= 0) {
            const TouchPt* f = Finger(g_dragFinger);
            if (!f) { g_dragHandle = -1; g_dragT = -1; padSet(); ReloadFrames(g_edit); }
            else {
                double t = std::clamp(xt(f->p.x), 0.0, dur);
                if (g_dragHandle == 0) p.in = std::min(t, p.out - 0.03); else p.out = std::max(t, p.in + 0.03);
                g_dragT = g_dragHandle == 0 ? p.in : p.out;
            }
        }
        if (IconButton(F.cell(), IC_PLAY, false, ui::ACCENT, "PLAY")) { PushPad(g_edit); TriggerPad(g_edit, true); }
        if (IconButton(F.cell(), IC_FIT, g_editZoom, ui::ACCENT2, "ZOOM")) g_editZoom = !g_editZoom;
        if (IconButton(F.cell(), IC_TRIM, false, ui::ACCENT, "TRIM SILENCE", p.full != nullptr)) {
            auto s = Slice(*p.full, p.in, p.out); p.in = std::min(p.in + LeadingSilence(*s), p.out - 0.03); padSet(); Toast("Silence cut from the start");
        }
        if (IconButton(F.cell(), IC_TUNE, p.inTune, ui::ACCENT2, "IN TUNE", p.full != nullptr)) {
            auto s = Slice(*p.full, p.in, p.out);
            double f = 0; int n = DetectPitch(*s, &f);
            if (n >= 12 && n <= 108 && f > 0) { p.root = n; p.cents = (float)(1200 * std::log2(f / (440 * std::pow(2.0, (n - 69) / 12.0)))); p.inTune = true; char m[64]; snprintf(m, sizeof(m), "It is %s %+d cents: tuned", NoteName(n).c_str(), (int)p.cents); Toast(m); }
            else { p.inTune = !p.inTune; Toast("No clear note (a drum?)"); }
            padSet();
        }
        F.label("TUNE");
        {
            Rectangle row = F.wide(70);
            float bw = (row.width - 5 * 8) / 6;
            auto tuneBy = [&](int d) { p.tune = std::clamp(p.tune + d, -36, 36); padSet(); TriggerPad(g_edit, true); };
            if (IconButton({ row.x, row.y, bw, row.height }, -1, false, ui::ACCENT, "-12")) tuneBy(-12);
            if (IconButton({ row.x + (bw + 8), row.y, bw, row.height }, -1, false, ui::ACCENT, "-1")) tuneBy(-1);
            Rectangle nr = { row.x + (bw + 8) * 2, row.y, bw * 2 + 8, row.height };
            ui::Box(nr, ui::NoteColor(p.root + p.tune));
            std::string nn = p.full ? NoteName(p.root + p.tune) : "-";
            ui::Text(nr.x + (nr.width - ui::TextW(nn, 40)) / 2, nr.y + 6, nn, 40, ui::INK);
            char tb[32]; snprintf(tb, sizeof(tb), "%+d st", p.tune);
            ui::Text(nr.x + (nr.width - ui::TextW(tb)) / 2, nr.y + 46, tb, 20, ui::INK);
            if (IconButton({ row.x + (bw + 8) * 4, row.y, bw, row.height }, -1, false, ui::ACCENT, "+1")) tuneBy(1);
            if (IconButton({ row.x + (bw + 8) * 5, row.y, bw, row.height }, -1, false, ui::ACCENT, "+12")) tuneBy(12);
        }
        F.label("HOW IT PLAYS");
        if (Cycle(F.cell(), "PLAY", &p.snd.mode, { "ONE SHOT", "WHILE HELD", "ON / OFF", "LOOP" }, IC_PLAY)) { padSet(); if (p.snd.mode == PM_LOOP) Toast("Tap: video + sound loop in time, tap again to stop"); if (p.snd.mode == PM_HOLD) Toast("Plays (and loops) while your finger is on it"); if (p.snd.mode == PM_TOGGLE) Toast("Tap to start it looping, tap again to stop"); }
        if (Toggle(F.cell(), "LOOP THE SOUND", &p.snd.loop, IC_LOOP)) padSet();
        if (Toggle(F.cell(), "REVERSE", &p.snd.reverse, IC_UNDO)) padSet();
        if (Toggle(F.cell(), p.snd.cut ? "CUTS ITSELF" : "OVERLAPS", &p.snd.cut, IC_CUT)) padSet();
        if (Slider(F.cell(), "VOLUME", &p.snd.gain, 0, 2, "%.2f", 1)) padSet();
        F.label("LOOP BUTTON (VIDEO + SOUND REPEAT, IN TIME)");
        if (Cycle(F.cell(), "LOOP", &p.snd.loopLen, { "THE CLIP", "1/2 BAR", "1 BAR", "2 BARS", "4 BARS" }, IC_LOOP)) padSet();
        if (Toggle(F.cell(), p.snd.loopFit ? "STRETCH TO FIT" : "CUT / WAIT", &p.snd.loopFit, IC_FIT)) padSet();
        F.label(p.full ? "PICTURE (THE SOUND STAYS, THE VIDEO SHOWS THIS)" : "PICTURE");
        if (IconButton(F.cell(), IC_IMAGE, !p.pic.empty(), ui::VALUE, p.pic.empty() ? "PICTURE: IMAGE / GIF / VIDEO" : "CHANGE THE PICTURE")) { g_picFor = g_edit; PickPicture(); }
        if (IconButton(F.cell(), IC_FILM, false, ui::ACCENT, "TAKE A PHOTO")) { g_picFor = g_edit; TakePhoto(); }
        if (p.cam && IconButton(F.cell(), IC_EYE, false, ui::ROSE, g_camFront ? "CAMERA: FRONT (TAP: BACK)" : "CAMERA: BACK (TAP: FRONT)")) { g_camFront = !g_camFront; StartCamera(g_camFront); Dirty(); }
        if (!p.pic.empty() && IconButton(F.cell(), IC_CLOSE, false, ui::DANGER, p.mi.hasV ? "BACK TO THE CLIP'S PICTURE" : "REMOVE THE PICTURE")) { ClearPicture(g_edit); Dirty(); }
        F.label("PAD");
        if (IconButton(F.cell(), IC_IMPORT, false, ui::ACCENT, "REPLACE")) { g_pickFor = g_edit; g_importMenu = true; g_screen = MAIN; }
        if (!p.cam && IconButton(F.cell(), IC_COPY, false, ui::ROSE, "COPY PAD: TAP A PAD TO PASTE")) { g_pasteFrom = g_edit; g_screen = MAIN; g_editMode = g_layoutMode = g_mixMode = false; g_playMode = false; Toast("PASTE: tap the pad that gets this clip (any group)", 5); }
#if !defined(PLATFORM_WEB)
        if (p.full && IconButton(F.cell(), IC_CUT, false, ui::ACCENT2, "AUTO-CHOP INTO THE EMPTY PADS")) AutoChop(g_edit);
#endif
        if (p.full) {   // CHOP 12 into the group on screen (it replaces those pads: tap twice)
            bool armed = Ko2Armed(-30);
            bool ko = Ko2Present();
            std::string gl(1, (char)('A' + g_group));
            std::string lb = armed ? "TAP AGAIN: REPLACES GROUP " + gl : ko ? "CHOP 12 INTO GROUP " + gl + " + KO II" : "CHOP 12 INTO GROUP " + gl;
            if (IconButton(F.cell(), IC_CUT, armed, ui::DANGER, lb.c_str(), !Ko2Busy())) {
                if (armed) { Ko2Arm(-99); ChopToGroup(g_edit, g_group, ko); g_screen = MAIN; }
                else Ko2Arm(-30);
            }
        }
        if (p.full && Ko2Present()) {
            bool armed = Ko2Armed(g_edit);
            std::string kp = std::string(1, (char)('A' + g_edit / GPADS)) + kKoLabel[g_edit % GPADS];
            if (IconButton(F.cell(), IC_EXPORT, armed, ui::DANGER, Ko2Busy() ? "KO II: SENDING..." : armed ? ("TAP AGAIN: TO KO II PAD " + kp).c_str() : ("SEND TO KO II PAD " + kp).c_str(), !Ko2Busy())) {
                if (armed) Ko2SendPads({ g_edit }, true); else Ko2Arm(g_edit);
            }
        }
        if (IconButton(F.cell(), IC_UNDO, false, ui::ACCENT, "ERASE ITS HITS")) {
            std::lock_guard<std::mutex> l(g_eng.m);
            g_undo.push_back(g_eng.seq());
            for (auto& pt : g_eng.pat) pt.erase(std::remove_if(pt.begin(), pt.end(), [&](const Hit& h) { return h.pad == g_edit; }), pt.end());
            Toast("Its hits are out of every pattern"); Dirty();
        }
        if (IconButton(F.cell(), IC_TRASH, false, ui::DANGER, "DELETE PAD")) {
            { std::lock_guard<std::mutex> l(g_eng.m); for (auto& pt : g_eng.pat) pt.erase(std::remove_if(pt.begin(), pt.end(), [&](const Hit& h) { return h.pad == g_edit; }), pt.end()); }
            ClearPad(g_edit); g_screen = MAIN; Dirty();
            EndScissorMode(); return;
        }
    } else if (g_tab == 1) {
        PadSound& S = p.snd;
        F.label("TONE");
        ch |= Slider(F.cell(), "LOW-PASS", &S.lpHz, 200, 20000, S.lpHz >= 19000 ? "off" : "%.0f Hz", 20000, true);
        ch |= Slider(F.cell(), "HIGH-PASS", &S.hpHz, 20, 4000, S.hpHz <= 25 ? "off" : "%.0f Hz", 20, true);
        ch |= Slider(F.cell(), "PAN", &S.pan, -1, 1, "%.2f", 0);
        F.label("SHAPE OF EVERY NOTE");
        ch |= Slider(F.cell(), "ATTACK", &S.attackMs, 0, 300, "%.0f ms", 2);
        ch |= Slider(F.cell(), "RELEASE", &S.releaseMs, 5, 1500, "%.0f ms", 30);
        ch |= Cycle(F.cell(), "STUTTER", &S.stutter, { "OFF", "1/8", "1/16", "1/32" }, IC_BEAT);
        F.label("COLOR");
        ch |= Slider(F.cell(), "BITCRUSH", &S.crush, 0, 1, "%.2f", 0);
        ch |= Slider(F.cell(), "ROOM", &S.room, 0, 1, "%.2f", 0);
        ch |= Slider(F.cell(), "ECHO", &S.echo, 0, 0.9f, "%.2f", 0);
        ch |= Cycle(F.cell(), "ECHO TIME", &S.echoTime, { "1/16", "1/8", "DOTTED 1/8", "1/4" }, IC_LOOP);
        F.label("GLITCH: GRANULAR");
        ch |= Slider(F.cell(), "GRAIN SIZE", &S.grainMs, 0, 400, S.grainMs < 10 ? "off" : "%.0f ms", 0);
        if (S.grainMs >= 10) {
            ch |= Slider(F.cell(), "DENSITY", &S.grainDens, 0, 1, "%.2f", 0.5f);
            ch |= Slider(F.cell(), "SPRAY", &S.grainSpray, 0, 1, "%.2f", 0.3f);
            ch |= Slider(F.cell(), "GRAIN PITCH", &S.grainPitch, 0, 12, "+-%.1f st", 0);
            ch |= Slider(F.cell(), "BACKWARDS", &S.grainRev, 0, 1, "%.2f", 0);
        }
        F.label("GLITCH: SLICES + TAPE");
        ch |= Slider(F.cell(), "SLICE SHUFFLE", &S.shuffle, 0, 1, S.shuffle < 0.01f ? "off" : "%.2f", 0);
        ch |= Cycle(F.cell(), "SLICE", &S.shuffleDiv, { "1/8", "1/16", "1/32" }, IC_BEAT);
        ch |= Slider(F.cell(), "TAPE STOP", &S.tapeStop, 0, 1, S.tapeStop < 0.01f ? "off" : "%.2f", 0);
        ch |= Slider(F.cell(), "WOBBLE", &S.wobble, 0, 1, S.wobble < 0.01f ? "off" : "%.2f", 0);
        F.label("GLITCH: DIGITAL");
        ch |= Slider(F.cell(), "RING MOD", &S.ring, 0, 1, S.ring < 0.01f ? "off" : "%.2f", 0);
        ch |= Slider(F.cell(), "DROPOUTS", &S.dropout, 0, 1, S.dropout < 0.01f ? "off" : "%.2f", 0);
        ch |= Slider(F.cell(), "CD SKIPS", &S.skip, 0, 1, S.skip < 0.01f ? "off" : "%.2f", 0);
        if (IconButton(F.cell(), IC_STAR, false, ui::ROSE, "RANDOM GLITCH")) {
            auto r = [] { return GetRandomValue(0, 1000) / 1000.0f; };
            S.grainMs = r() < 0.4f ? 20 + r() * 200 : 0; S.grainDens = r(); S.grainSpray = r(); S.grainPitch = r() < 0.5f ? 0 : r() * 12; S.grainRev = r() * 0.5f;
            S.shuffle = r() < 0.5f ? r() * 0.8f : 0; S.shuffleDiv = GetRandomValue(0, 2);
            S.tapeStop = r() < 0.4f ? r() : 0; S.wobble = r() < 0.4f ? r() * 0.7f : 0;
            S.ring = r() < 0.25f ? r() : 0; S.dropout = r() < 0.3f ? r() * 0.5f : 0; S.skip = r() < 0.4f ? r() * 0.6f : 0;
            ch = true;
        }
        if (IconButton(F.cell(), IC_CLOSE, false, ui::DANGER, "NO EFFECTS")) { PadSound d; d.gain = S.gain; d.mode = S.mode; d.loop = S.loop; d.cut = S.cut; d.reverse = S.reverse; S = d; ch = true; }
        if (ch) padSet();
    } else if (g_tab == 2) {
        PadLook& L = p.look;
        F.label("ON EVERY HIT");
        int hc = cols == 2 ? 2 : 1;
        (void)hc;
        ch |= Toggle(F.cell(), "MIRROR ALTERNATE", &L.flipAlt); ch |= Toggle(F.cell(), "ZOOM PUNCH", &L.zoomPunch);
        ch |= Toggle(F.cell(), "FLASH", &L.flash); ch |= Toggle(F.cell(), "SHAKE", &L.shake);
        ch |= Toggle(F.cell(), "BOUNCE", &L.bounce); ch |= Toggle(F.cell(), "SQUASH", &L.squash);
        ch |= Toggle(F.cell(), "SPIN", &L.spin); ch |= Toggle(F.cell(), "SLIDE IN", &L.slideIn);
        ch |= Toggle(F.cell(), "INVERT ALTERNATE", &L.invertAlt); ch |= Toggle(F.cell(), "STROBE", &L.strobe);
        ch |= Toggle(F.cell(), "RGB SPLIT", &L.rgbHit); ch |= Toggle(F.cell(), "GLITCH", &L.glitchHit);
        ch |= Toggle(F.cell(), "COLOR BY NOTE", &L.hueByPitch); ch |= Toggle(F.cell(), "FADE OUT", &L.fade);
        F.label("COLOR");
        ch |= Slider(F.cell(), "BRIGHTNESS", &L.bright, 0, 2.5f, "%.2f", 1); ch |= Slider(F.cell(), "CONTRAST", &L.contrast, 0, 3, "%.2f", 1);
        ch |= Slider(F.cell(), "SATURATION", &L.sat, 0, 3, "%.2f", 1); ch |= Slider(F.cell(), "HUE", &L.hue, -180, 180, "%.0f", 0);
        ch |= Slider(F.cell(), "POSTERIZE", &L.posterize, 0, 16, "%.0f", 0); ch |= Slider(F.cell(), "OPACITY", &L.opacity, 0, 1, "%.2f", 1);
        ch |= Toggle(F.cell(), "BLACK & WHITE", &L.gray); ch |= Toggle(F.cell(), "NEGATIVE", &L.invert);
        F.label("DISTORT");
        ch |= Slider(F.cell(), "BLUR", &L.blur, 0, 12, "%.1f", 0); ch |= Slider(F.cell(), "PIXELATE", &L.pixelate, 0, 40, "%.0f", 0);
        ch |= Slider(F.cell(), "RGB SPLIT", &L.rgbSplit, 0, 30, "%.0f", 0); ch |= Slider(F.cell(), "WAVE", &L.wave, 0, 1, "%.2f", 0);
        ch |= Cycle(F.cell(), "KALEIDO", &L.mirror, { "OFF", "LEFT = RIGHT", "TOP = BOTTOM", "4-WAY" });
        ch |= Slider(F.cell(), "ZOOM", &L.zoom, 0.3f, 3, "%.2f", 1);
        ch |= Slider(F.cell(), "ROTATE", &L.rotate, -180, 180, "%.0f", 0);
        F.label("IN THE BOX");
        ch |= Cycle(F.cell(), "FIT", &L.fit, { "FILL", "SHOW ALL" });
        ch |= Cycle(F.cell(), "NOT PLAYING", &L.idle, { "VISIBLE", "FADED", "HIDDEN" });
        ch |= Cycle(F.cell(), "VIDEO SPEED", &L.vidSpeed, { "NORMAL", "FOLLOWS PITCH", "FIT THE NOTE" }, IC_FILM);
        if (IconButton(F.cell(), IC_CLOSE, false, ui::DANGER, "NO EFFECTS")) { PadLook d; d.box = L.box; d.chroma = L.chroma; d.keyColor = L.keyColor; d.keyTol = L.keyTol; d.keySoft = L.keySoft; d.lumaKey = L.lumaKey; d.shape = L.shape; L = d; ch = true; }
        if (ch) Dirty();
    } else {
        PadLook& L = p.look;
        F.label("REMOVE A COLOR (GREEN SCREEN)");
        ch |= Toggle(F.cell(), "REMOVE COLOR", &L.chroma, IC_EYE);
        {
            Rectangle r = F.cell();
            if (IconButton({ r.x, r.y, r.width - 80, r.height }, IC_PICK, g_pickColor, ui::VALUE, "PICK ON PICTURE")) g_pickColor = !g_pickColor;
            ui::Box({ r.x + r.width - 72, r.y, 72, r.height }, L.keyColor); ui::BoxLine({ r.x + r.width - 72, r.y, 72, r.height }, ui::TEXT);
        }
        if (IconButton(F.cell(), IC_WAND, false, ui::ACCENT, "AUTO (BACKGROUND)", p.fn > 0)) {
            // the most common color along the picture's border
            std::map<int, std::array<long, 4>> hist;
            auto add = [&](int x, int y) { const uint8_t* q = &p.frames[((size_t)y * p.fw + x) * 3]; int key = (q[0] >> 4) << 8 | (q[1] >> 4) << 4 | (q[2] >> 4); auto& h = hist[key]; h[0] += q[0]; h[1] += q[1]; h[2] += q[2]; h[3]++; };
            for (int x = 0; x < p.fw; x += 2) { add(x, 0); add(x, p.fh - 1); }
            for (int y = 0; y < p.fh; y += 2) { add(0, y); add(p.fw - 1, y); }
            long best = 0; std::array<long, 4> bh{};
            for (auto& kv : hist) if (kv.second[3] > best) { best = kv.second[3]; bh = kv.second; }
            if (best) { L.keyColor = { (unsigned char)(bh[0] / best), (unsigned char)(bh[1] / best), (unsigned char)(bh[2] / best), 255 }; L.chroma = true; ch = true; Toast("Background color picked"); }
        }
        ch |= Toggle(F.cell(), "CLEAN EDGES", &L.spill);
        ch |= Slider(F.cell(), "TOLERANCE", &L.keyTol, 0.01f, 0.6f, "%.2f", 0.18f);
        ch |= Slider(F.cell(), "SOFTNESS", &L.keySoft, 0.01f, 0.5f, "%.2f", 0.1f);
        F.label("REMOVE DARK OR LIGHT (LIGHT KEY)");
        ch |= Cycle(F.cell(), "LIGHT KEY", &L.lumaKey, { "OFF", "REMOVE DARK", "REMOVE LIGHT" }, IC_EYE);
        ch |= Slider(F.cell(), "AMOUNT", &L.lumaTol, 0.01f, 0.8f, "%.2f", 0.15f);
        F.label("SHAPE");
        ch |= Cycle(F.cell(), "SHAPE", &L.shape, { "BOX", "CIRCLE", "POLYGON", "STAR", "HEART", "DIAMOND" }, IC_SHAPE);
        ch |= Slider(F.cell(), "SIDES", &L.sides, 3, 12, "%.0f", 6);
        ch |= Slider(F.cell(), "SIZE", &L.shapeSize, 0.2f, 1.5f, "%.2f", 0.95f);
        ch |= Slider(F.cell(), "ROUND CORNERS", &L.round, 0, 0.5f, "%.2f", 0);
        ch |= Slider(F.cell(), "OUTLINE", &L.outline, 0, 20, "%.0f px", 0);
        ch |= Slider(F.cell(), "SPIN", &L.spinShape, -360, 360, "%.0f deg/s", 0);
        if (ch) Dirty();
    }
    F.finish();
    EndScissorMode();
}

static void DrawExport() {
    ui::Box({ 0, 0, LW, LH }, ui::PANEL);
    ui::Text(24, 22, "MAKE THE VIDEO", 30, ui::TEXT);
    ExportJob& E = g_exp;
    if (!E.on && IconButton({ LW - 170, 10, 158, 66 }, IC_CLOSE, false, ui::ACCENT, "BACK")) { g_screen = MAIN; return; }
    float x0 = 40, y = 100, colW = g_portrait ? LW - 80 : 760;
    ui::Text(x0, y, "SHAPE", 20, ui::DIM); y += 30;
    const char* fn[3] = { "16:9", "9:16", "1:1" };
    float sw = (colW - 2 * 16) / 3;
    for (int i = 0; i < 3; i++) {
        Rectangle r = { x0 + i * (sw + 16), y, sw, 140 };
        bool on = g_format == i;
        if (IconButton(r, -1, on, ui::ACCENT2) && !E.on) { g_format = i; ApplyLayout(g_layout); Dirty(); }
        float w = i == 0 ? 96 : i == 1 ? 54 : 80, h = i == 0 ? 54 : i == 1 ? 96 : 80;
        DrawRectangleLinesEx({ r.x + (r.width - w) / 2, r.y + 12, w, h }, 3, on ? ui::INK : ui::TEXT);
        ui::Text(r.x + (r.width - ui::TextW(fn[i])) / 2, r.y + 112, fn[i], 20, on ? ui::INK : ui::TEXT);
    }
    y += 160;
    bool hasChain; { std::lock_guard<std::mutex> l(g_eng.m); hasChain = !g_eng.chain.empty(); }
    ui::Text(x0, y, "WHAT TO PLAY", 20, ui::DIM); y += 30;
    int opts[4] = { 1, 2, 4, 8 };
    float ow = (colW - 4 * 12) / 5;
    for (int i = 0; i < 4; i++) {
        char bb[16]; snprintf(bb, sizeof(bb), "%dx LOOP", opts[i]);
        if (IconButton({ x0 + i * (ow + 12), y, ow, 80 }, -1, !g_expSong && g_expLoops == opts[i], ui::ACCENT2, bb) && !E.on) { g_expLoops = opts[i]; g_expSong = false; }
    }
    if (IconButton({ x0 + 4 * (ow + 12), y, ow, 80 }, IC_SONG, g_expSong, ui::ROSE, "SONG", hasChain) && !E.on) g_expSong = true;
    y += 96;
    double secs = 0;
    { std::lock_guard<std::mutex> l(g_eng.m); if (g_expSong && hasChain) for (int c : g_eng.chain) secs += g_eng.loopLenOf(c) / (double)PSR; else secs = g_eng.loopLen() / (double)PSR * g_expLoops; }
    char sb[64]; snprintf(sb, sizeof(sb), "%.1f seconds of video", secs);
    ui::Text(x0, y, sb, 20, ui::VALUE); y += 40;
    Rectangle go = { x0, y, colW, 96 };
    if (E.on) {
        ui::Box(go, ui::BG);
        float k = E.total ? (float)E.frame / E.total : 0;
        ui::Box({ go.x, go.y, go.width * k, go.height }, ui::ACCENT);
        char pb[32]; snprintf(pb, sizeof(pb), "%d%%", (int)(k * 100));
        ui::TextCenter(go, pb, 40, ui::TEXT);
    } else {
        Rectangle mk = { go.x, go.y, go.width * 0.58f, go.height }, tk = { go.x + go.width * 0.58f + 12, go.y, go.width * 0.42f - 12, go.height };
        if (IconButton(mk, IC_EXPORT, true, ui::VALUE, "MAKE IT")) {
            bool any; { std::lock_guard<std::mutex> l(g_eng.m); any = false; for (auto& pt : g_eng.pat) any |= !pt.empty(); }
            if (!any) Toast("Record something first (REC, then play the pads)");
            else ExportStart();
        }
        if (tk.width > 0 && IconButton(tk, -1, false, ui::DANGER, "LIVE TAKE")) { TakeStart(); if (g_take) g_screen = MAIN; }
        if (tk.width > 0) DrawCircle((int)(tk.x + 30), (int)(tk.y + tk.height / 2), 12, ui::DANGER);
    }
    y += 112;
#if defined(PLATFORM_WEB)
    if (E.done && E.ok) {
        float bw = (colW - 12) / 2;
        if (IconButton({ x0, y, bw, 90 }, IC_SAVE, true, ui::ACCENT, "DOWNLOAD")) SaveVideoAs(E.path);
        if (IconButton({ x0 + bw + 12, y, bw, 90 }, IC_EXPORT, false, ui::ACCENT, "SHARE")) ShareVideo(E.path);
        ui::Text(x0, y + 104, "MAKE IT: the loop or the song. LIVE TAKE: records what you play.", 20, ui::DIM);
    } else ui::Text(x0, y, "MAKE IT: the loop or the song. LIVE TAKE: records what you play, live.", 20, ui::DIM);
    if (false) {
#else
    if (E.done && E.ok) {
#endif
        float bw = (colW - 2 * 12) / 3;
        if (IconButton({ x0, y, bw, 90 }, IC_SAVE, true, ui::ACCENT, "SAVE AS...")) SaveVideoAs(E.path);
        if (IconButton({ x0 + bw + 12, y, bw, 90 }, IC_IMAGE, false, ui::ACCENT, "GALLERY")) SaveToGallery(E.path);
        if (IconButton({ x0 + (bw + 12) * 2, y, bw, 90 }, IC_EXPORT, false, ui::ACCENT, "SHARE")) ShareVideo(E.path);
        ui::Text(x0, y + 104, "SAVE AS: choose the folder. GALLERY: Movies/PinguusPocket.", 20, ui::DIM);
    }
    // a still of the video
    int W, H; OutputSize(W, H);
    Rectangle pa = g_portrait ? Rectangle{ 40, y + 150, LW - 80, LH - (y + 150) - 30 } : Rectangle{ 840, 100, LW - 880, LH - 140 };
    float k = std::min(pa.width / W, pa.height / H);
    if (g_view_rt.id && pa.height > 50) DrawTexturePro(g_view_rt.texture, { 0, 0, (float)g_view_rt.texture.width, -(float)g_view_rt.texture.height }, { pa.x + (pa.width - W * k) / 2, pa.y + (pa.height - H * k) / 2, W * k, H * k }, { 0, 0 }, 0, WHITE);
}

// ---------------------------------------------------------------- picked files and finished loads
// a new picture in the video: the template again, or (boxes placed by hand) a spot of its own
static void PlaceNewPicture(int pad) {
    Pad& p = g_pad[pad];
    if (!g_layoutCustom) {
        if (g_groupVideo) { int keep = g_group; g_group = pad / GPADS; ApplyLayout(g_layoutG[g_group]); g_group = keep; }   // its group's template
        else ApplyLayout(g_layout);
        return;
    }
    int n = 0, k = 0; for (int i = 0; i < NPAD; i++) if (g_pad[i].used && g_pad[i].fn > 0 && (!g_groupVideo || i / GPADS == pad / GPADS)) { if (i == pad) k = n; n++; }
    int W, H; OutputSize(W, H); Box01 nb = LayoutBox(0, k, n, (float)W / H); p.look.box = nb; for (auto& sc : g_scene) sc[pad] = nb;
}
static void ApplyPicked() {
    std::vector<std::string> files;
    { std::lock_guard<std::mutex> l(g_pickM); files.swap(g_picked); }
    bool newPads = false;
    for (auto& f : files) {
        if (g_picFor >= 0) {   // PICTURE / PHOTO from the editor
            int t = g_picFor; g_picFor = -1;
            if (f.empty() || !g_pad[t].used) continue;   // cancelled
            g_pad[t].placeBox = g_pad[t].fn == 0;          // a sound getting its first picture: give it a box in the video
            if (g_test.on) g_testLog += "picture for pad " + std::to_string(t) + " " + f + "\n";
            if (IsPicture(f)) g_pad[t].look.fit = 1;
            StartPicture(t, f);
            continue;
        }
        if (f.empty()) continue;
        int target = -1;
        if (g_pickFor >= 0) { target = g_pickFor; g_pickFor = -1; if (g_pad[target].used) { PadLook keep = g_pad[target].look; PadSound ks = g_pad[target].snd; ClearPad(target); g_pad[target].look = keep; g_pad[target].snd = ks; } }
        else for (int j = 0; j < NPAD; j++) { int i = (g_group * GPADS + j) % NPAD; if (!g_pad[i].used) { target = i; break; } }
        if (target < 0) { Toast("All 48 pads are full: hold a pad to replace it"); break; }
        if (g_test.on) g_testLog += "start pad " + std::to_string(target) + " " + f + "\n";
        StartLoad(target, f);
        if (IsPicture(f)) g_pad[target].look.fit = 1;   // a PNG / GIF shows whole in its box (not cut)
    }
    (void)newPads;
}
static void ApplyResults() {
    std::deque<LoadResult> rs;
    { std::lock_guard<std::mutex> l(g_resM); rs.swap(g_results); }
    for (auto& r : rs) {
        Pad& p = g_pad[r.pad];
        if (r.kind == 2) {   // pictures of the whole clip, for the trim view
            p.scrubLoading = false;
            if (r.ok && r.fn > 0 && g_screen == EDIT && r.pad == g_edit) { p.scrub = std::move(r.frames); p.sw = r.fw; p.sh = r.fh; p.sn = r.fn; p.sfps = r.vfps; p.scrubFrame = -1; }
            continue;
        }
        if (r.kind == 3) {   // the pad's own picture
            if (r.version != p.picVersion || !p.used) continue;
            if (!r.ok) { Toast(BaseNameOf(r.path) + ": " + r.err); p.pic.clear(); p.placeBox = false; continue; }
            p.frames = std::move(r.frames); p.alpha = std::move(r.alpha); p.fw = r.fw; p.fh = r.fh; p.fn = r.fn; p.vfps = r.vfps; p.still = r.still; p.gif = r.gif; p.texFrame = -1;
            if (p.placeBox) { p.placeBox = false; PlaceNewPicture(r.pad); }
            Dirty();
            continue;
        }
        if (r.version != p.version) continue;   // replaced meanwhile
        if (r.kind == 1 && !p.pic.empty()) continue;   // it shows its own picture
        if (r.kind == 0) {
            p.loading = false;
            if (!r.ok) { Toast(p.name + ": " + r.err); if (g_test.on) g_testLog += "load failed: " + p.path + "\n"; ClearPad(r.pad); continue; }
            p.mi = r.mi; p.full = r.full; p.in = r.in; p.out = r.out; p.root = r.root; p.cents = r.cents;
            SavedPad& sv = g_saved[r.pad];
            bool fromProject = sv.has;
            if (!p.pic.empty()) r.fn = 0;   // it shows its own picture
            if (!fromProject && r.ok && r.fn > 0) { p.frames = std::move(r.frames); p.alpha = std::move(r.alpha); p.fw = r.fw; p.fh = r.fh; p.fn = r.fn; p.vfps = r.vfps; p.still = r.still; p.gif = r.gif; p.texFrame = -1; r.fn = 0;
                PlaceNewPicture(r.pad);
            }
            if (sv.has) { if (sv.in >= 0) { p.in = sv.in; p.out = sv.out; } p.tune = sv.tune; p.inTune = sv.inTune; sv = SavedPad(); if (p.mi.hasV && !IsPicture(p.path)) ReloadFrames(r.pad); }
            Dirty();
        }
        if (r.ok && r.fn > 0) { p.frames = std::move(r.frames); p.alpha = std::move(r.alpha); p.fw = r.fw; p.fh = r.fh; p.fn = r.fn; p.vfps = r.vfps; p.still = r.still; p.gif = r.gif; p.texFrame = -1; }
        if (p.placeBox && p.fn > 0) { p.placeBox = false; PlaceNewPicture(r.pad); }
        PushPad(r.pad);
    }
}

// ---------------------------------------------------------------- VIDEO FX (the phone)
static float g_fxScroll = 0;
static int g_fxPreset = -1;
static void DrawFx() {
    ui::Box({ 0, 0, LW, LH }, ui::PANEL);
    ui::Text(24, 22, "VIDEO FX", 30, ui::TEXT);
    if (IconButton({ LW - 170, 10, 158, 66 }, IC_CHECK, true, ui::ACCENT, "DONE")) { g_screen = MAIN; Dirty(); return; }
    bool playing; { std::lock_guard<std::mutex> l(g_eng.m); playing = g_eng.playing; }
    if (IconButton({ LW - 350, 10, 166, 66 }, g_rackUser.on ? IC_CHECK : IC_CLOSE, g_rackUser.on, ui::ROSE, g_rackUser.on ? "FX ON" : "FX OFF")) { g_rackUser.on = !g_rackUser.on; Dirty(); }
    if (IconButton({ LW - 450, 10, 86, 66 }, playing ? IC_STOP : IC_PLAY, playing)) {
        std::lock_guard<std::mutex> l(g_eng.m);
        g_eng.playing = !g_eng.playing; g_eng.recording = false; g_eng.pos = 0; g_eng.pass = 0;
        if (!g_eng.playing) for (int i = 0; i < NPAD; i++) { g_eng.latched[i] = false; g_eng.looping[i] = false; g_eng.release(i, 0); }
    }
    Rectangle pic, pads, ctrl;
    if (!g_portrait) { pic = { 16, 96, 600, 338 }; pads = { 16, 446, 600, LH - 462 }; ctrl = { 640, 96, LW - 656, LH - 112 }; }
    else { pic = { 16, 90, LW - 32, (LW - 32) * 9 / 16 }; pads = { 16, pic.y + pic.height + 10, LW - 32, 250 }; ctrl = { 16, pads.y + pads.height + 10, LW - 32, LH - (pads.y + pads.height + 10) - 16 }; }
    ui::Box(pic, BLACK);
    if (g_view_rt.id) {
        float k = std::min(pic.width / g_view_rt.texture.width, pic.height / g_view_rt.texture.height);
        float w = g_view_rt.texture.width * k, h = g_view_rt.texture.height * k;
        DrawTexturePro(g_view_rt.texture, { 0, 0, (float)g_view_rt.texture.width, -(float)g_view_rt.texture.height }, { pic.x + (pic.width - w) / 2, pic.y + (pic.height - h) / 2, w, h }, { 0, 0 }, 0, WHITE);
    }
    // the pads, small: play while you turn the knobs
    float pw = (pads.width - 2 * 6) / 3, ph = (pads.height - 3 * 6) / 4;
    for (int i = g_group * GPADS; i < (g_group + 1) * GPADS; i++) {
        int k = i % GPADS;
        Rectangle r = { pads.x + (k % 3) * (pw + 6), pads.y + (k / 3) * (ph + 6), pw, ph };
        bool used = g_pad[i].used;
        ui::Box(r, Held(r) && used ? kPadColors[i] : ui::PANEL2);
        DrawRectangleLinesEx(r, 2, used ? kPadColors[i] : ui::LINE);
        if (used) ui::Text(r.x + 6, r.y + 4, ui::Ellipsis(g_pad[i].name, r.width - 12), 20, ui::TEXT);
        for (auto& t : g_tp) if (!WasDown(t.id) && !g_eaten && used && CheckCollisionPointRec(t.p, r)) { TriggerPad(i, true, TouchVel(t.force)); if (g_phone.vibrate) Vibrate(12); g_eaten = true; }
    }
    BeginScissorMode((int)(ctrl.x * g_scale + g_off.x), (int)(ctrl.y * g_scale + g_off.y), (int)(ctrl.width * g_scale), (int)(ctrl.height * g_scale));
    int cols = ctrl.width > 700 ? 2 : 1;
    Flow F(ctrl, &g_fxScroll, cols);
    RackSettings& R = g_rackUser;
    bool ch = false;
    F.label("PRESETS (TAP ONE)");
    {
        int pc = ctrl.width > 700 ? 4 : 3;
        Flow G(F.area, &g_fxScroll, pc); G.y = F.y; G.rowY = F.y;
        for (int i = 0; i < kRackPresetCount; i++) {
            Rectangle r = G.cell(64);
            if (IconButton(r, -1, g_fxPreset == i, ui::ROSE, kRackPresets[i].name)) {
                RackSettings b = R; R = kRackPresets[i].s;
                R.beatZoom = b.beatZoom; R.beatFlash = b.beatFlash; R.beatNeg = b.beatNeg; R.beatPreset = b.beatPreset;
                g_fxPreset = i; ch = true;
            }
        }
        F.y = G.col ? G.rowY + 64 + G.gap : G.y; F.rowY = F.y; F.col = 0;
    }
    F.label("FEEDBACK (THE LAST PICTURE COMES BACK)");
    ch |= Slider(F.cell(), "AMOUNT", &R.fb, 0, 0.98f, "%.2f", 0);
    ch |= Slider(F.cell(), "ZOOM", &R.zoom, -1, 1, "%.2f", 0);
    ch |= Slider(F.cell(), "TURN", &R.rot, -90, 90, "%.0f", 0);
    ch |= Slider(F.cell(), "HUE DRIFT", &R.hue, -1, 1, "%.2f", 0);
    ch |= Slider(F.cell(), "MOVE X", &R.dx, -0.5f, 0.5f, "%.2f", 0);
    ch |= Slider(F.cell(), "MOVE Y", &R.dy, -0.5f, 0.5f, "%.2f", 0);
    ch |= Slider(F.cell(), "WARP", &R.warp, 0, 1, "%.2f", 0);
    ch |= Cycle(F.cell(), "MIX", &R.blend, { "TRAILS", "UNDER", "ADD", "DIFFERENCE" }, IC_WAVE);
    ch |= Cycle(F.cell(), "MIRROR", &R.mirror, { "OFF", "LEFT | RIGHT", "TOP | BOTTOM", "FOUR", "KALEIDO" }, IC_SPLIT);
    F.label("TIME (THE LAST 16 FRAMES)");
    ch |= Cycle(F.cell(), "TIME", &R.time, { "OFF", "SLIT-SCAN DOWN", "SLIT-SCAN ACROSS", "ECHO", "STUTTER", "SHUFFLE" }, IC_FILM);
    ch |= Slider(F.cell(), "HOW FAR BACK", &R.depth, 0, 1, "%.2f", 0.6f);
    F.label("COLOR");
    ch |= Cycle(F.cell(), "MAP", &R.cmap, { "OFF", "FIRE", "OCEAN", "RAINBOW", "JET", "THERMAL", "TOXIC", "BONE" }, IC_IMAGE);
    ch |= Cycle(F.cell(), "CHANNELS", &R.chan, { "RGB", "BGR", "BRG", "GRB" }, IC_SHAPE);
    ch |= Slider(F.cell(), "ACID", &R.poster, 0, 1, "%.2f", 0);
    ch |= Slider(F.cell(), "RAINBOW", &R.rainbow, 0, 1, "%.2f", 0);
    F.label("ON THE BEAT (WHILE IT PLAYS)");
    ch |= Toggle(F.cell(), "ZOOM PULSE", &R.beatZoom, IC_BEAT);
    ch |= Toggle(F.cell(), "FLASH", &R.beatFlash, IC_STAR);
    ch |= Toggle(F.cell(), "NEGATIVE", &R.beatNeg, IC_EYE);
    ch |= Cycle(F.cell(), "NEW PRESET", &R.beatPreset, { "OFF", "EVERY BAR", "EVERY 2 BARS", "EVERY 4 BARS" }, IC_LOOP);
    F.finish();
    EndScissorMode();
    if (ch) { if (!R.on) R.on = true; Dirty(); }
}

// ---------------------------------------------------------------- EP-133 K.O. II (Teenage Engineering)
// MIDI: its pads (group A + B) play the pads; its clock / start / stop drive the tempo,
// or Pocket sends them. SysEx FILE protocol (unofficial, community reverse-engineered,
// see github.com/kmorrill/ep-series-sysex, MIT): Pocket's pads go to FREE sound slots,
// never overwriting, never touching projects. Any firmware error frame stops it all.
static int JsonInt(const std::string& js, const std::string& key);
static bool Ko2Present() { std::string n = MidiOutName(); return n.find("EP-133") != std::string::npos || n.find("EP133") != std::string::npos || n.find("K.O.") != std::string::npos; }
static std::vector<uint8_t> Pack7(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> o;
    for (size_t i = 0; i < raw.size(); i += 7) {
        uint8_t fl = 0; size_t start = o.size(); o.push_back(0);
        for (size_t k = 0; k < 7 && i + k < raw.size(); k++) { if (raw[i + k] & 0x80) fl |= (uint8_t)(1 << k); o.push_back(raw[i + k] & 0x7F); }
        o[start] = fl;
    }
    return o;
}
static std::vector<uint8_t> Unpack7(const uint8_t* e, size_t n) {
    std::vector<uint8_t> raw;
    for (size_t i = 0; i < n;) { uint8_t fl = e[i++]; for (int k = 0; k < 7 && i < n; k++) { uint8_t c = e[i++]; if (fl & (1 << k)) c |= 0x80; raw.push_back(c); } }
    return raw;
}
struct Ko2Up { int pad = -1, slot = 0; std::string name; std::vector<uint8_t> pcm; bool failed = false, renamed = false; };
// a name the KO II takes: letters, numbers, space - _ ; 16 characters at most (longer: "invalid length",
// tested on a real KO II); a number at the end (the chops: "clip 12") is kept
static std::string KoName(const std::string& in) {
    std::string s;
    for (char c : in) { if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') s += c; else if (!s.empty() && s.back() != ' ') s += ' '; }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    const size_t MAXN = 16;
    if (s.size() <= MAXN) return s;
    size_t k = s.find_last_of(' ');
    std::string tail = (k != std::string::npos && k + 1 < s.size() && s.find_first_not_of("0123456789", k + 1) == std::string::npos && s.size() - k <= 5) ? s.substr(k) : "";
    std::string head = s.substr(0, MAXN - tail.size());
    while (!head.empty() && head.back() == ' ') head.pop_back();
    return head + tail;
}
struct Ko2Client {
    int step = 0;                       // 0 idle
    int reqId = 1, waitId = -1, waitCmd = 5;
    double sentAt = 0, timeout = 3, waitUntil = 0;
    int putBytes = 433, listPage = 0;
    std::vector<int> used;              // slots that already have a sound
    std::vector<Ko2Up> ups; size_t cur = 0, off = 0; int page = 0;
    std::string msg;                    // last result / error, shown in the KO II tab
    int sent = 0;
    bool listOnly = false;              // just read the list of sounds (the probe)
    bool assign = false;                // also put each sound on its pad (same group + key) of the KO II's open project
    int active = 0;                     // that project's file id (3000 = project 1)
    std::vector<std::pair<int, std::string>> backup;   // what each KO II pad had (for UNDO)
    bool undo = false; std::vector<std::pair<int, std::string>> undoList; size_t undoIdx = 0;
    double armUntil = 0; int armPad = -2;   // a second tap to confirm (-1 = all pads, -10-g a group, -20-g bring a group, -30 chop)
    // reading the KO II's pads (names), and bringing their sounds into Pocket
    bool reading = false, bring = false; int readFrom = 0, readTo = 0, readAt = 0;
    struct PadInfo { int sym = -1; int64_t a = 0, b = -1; };
    PadInfo info[48];
    std::vector<int> syms; size_t si = 0;
    std::map<int, std::string> symName; std::map<int, int> symRate, symCh; std::map<int, std::vector<uint8_t>> symPcm;
    uint32_t getSize = 0, getNeed = 0; int getPage = 0; std::vector<uint8_t> getData;
    int wantGroup = -1;                     // the group to show on the KO II (when it is free)
    std::vector<std::string> fails;         // sounds the KO II refused (the rest go on)
    int assigned = 0, tries = 0;            // pads checked on the KO II after the change
    std::string log;                        // ko2_log.txt: every request and answer of the last send (data pages: the first only)
} g_ko;
static std::string KoHex(const std::vector<uint8_t>& v, size_t n) { std::string o; char b[4]; for (size_t i = 0; i < v.size() && i < n; i++) { snprintf(b, 4, "%02x ", v[i]); o += b; } return o; }
static void KoLog(const std::string& s) { if (g_ko.log.size() < 400000) { char t[32]; snprintf(t, sizeof(t), "%9.3f ", GetTime()); g_ko.log += t + s + "\n"; } }
static void KoSend(int cmd, const std::vector<uint8_t>& raw, double timeout = 3) {
    int id = g_ko.reqId++ & 0x0FFF; if (g_ko.reqId > 0x0FFF) g_ko.reqId = 1;
    std::vector<uint8_t> f = { 0xF0, 0x00, 0x20, 0x76, 0x33, 0x40, (uint8_t)(0x60 | ((id >> 7) & 0x1F)), (uint8_t)(id & 0x7F), (uint8_t)cmd };
    std::vector<uint8_t> pk = Pack7(raw);
    f.insert(f.end(), pk.begin(), pk.end()); f.push_back(0xF7);
    g_ko.waitId = id; g_ko.waitCmd = cmd; g_ko.sentAt = GetTime(); g_ko.timeout = timeout;
    if (!(raw.size() > 2 && raw[0] == 0x02 && raw[1] == 0x01 && g_ko.page > 0 && g_ko.off < (g_ko.ups.empty() ? 0 : g_ko.ups[std::min(g_ko.cur, g_ko.ups.size() - 1)].pcm.size())))
        KoLog("> step " + std::to_string(g_ko.step) + " id " + std::to_string(id) + ": " + KoHex(raw, 48) + (raw.size() > 48 ? "... (" + std::to_string(raw.size()) + " bytes)" : ""));
    if (!MidiSend(f.data(), (int)f.size())) { g_ko.msg = "Could not send to the KO II"; g_ko.step = 0; }
}
static void KoFail(const std::string& why) {
    g_ko.msg = why; g_ko.step = 0; g_ko.ups.clear(); Toast("KO II: " + why, 6);
    KoLog("FAILED: " + why); WriteAllFile(g_data + "ko2_log.txt", g_ko.log);
}
static void be16(std::vector<uint8_t>& v, int x) { v.push_back((uint8_t)(x >> 8)); v.push_back((uint8_t)x); }
static void be32(std::vector<uint8_t>& v, uint32_t x) { v.push_back((uint8_t)(x >> 24)); v.push_back((uint8_t)(x >> 16)); v.push_back((uint8_t)(x >> 8)); v.push_back((uint8_t)x); }
// a pad's cut, as the KO II wants it: 46875 Hz, mono, 16-bit, 40 s at most
static std::vector<uint8_t> Ko2Pcm(const Pad& p) {
    std::vector<uint8_t> o;
    if (!p.full) return o;
    auto s = Slice(*p.full, p.in, p.out);
    std::shared_ptr<AudioBuf> rv = p.snd.reverse ? ReversedBuf(*s) : s;
    const AudioBuf& a = *rv;
    double ratio = (double)PSR / 46875.0;
    int64_t n = std::min<int64_t>((int64_t)(a.frames / ratio), 46875LL * 40);
    o.resize((size_t)n * 2);
    for (int64_t i = 0; i < n; i++) {
        double x = i * ratio; int64_t j = (int64_t)x; double f = x - j;
        int64_t j1 = std::min<int64_t>(j + 1, a.frames - 1);
        float l = (float)(a.d[j * 2] * (1 - f) + a.d[j1 * 2] * f), r = (float)(a.d[j * 2 + 1] * (1 - f) + a.d[j1 * 2 + 1] * f);
        int v = (int)std::lround(std::clamp((l + r) * 0.5f * p.snd.gain, -1.0f, 1.0f) * 32767);
        o[(size_t)i * 2] = (uint8_t)(v & 0xFF); o[(size_t)i * 2 + 1] = (uint8_t)((v >> 8) & 0xFF);
    }
    return o;
}
// WITH AUDIO FX: the pad played once by an engine of its own, offline (its tune, filters, crush, glitch,
// echo, room, reverse, stutter, volume), tails included, 40 s at most -> 46875 Hz mono 16-bit
static std::vector<uint8_t> Ko2PcmFx(int i) {
    std::vector<uint8_t> o;
    static std::unique_ptr<Engine> e;   // one, kept (its echo lines are big)
    if (!e) e = std::make_unique<Engine>();
    PadSound s;
    { std::lock_guard<std::mutex> l(g_eng.m); s = g_eng.pad[i]; e->bpm = g_eng.bpm; e->beats = g_eng.beats; }
    if (!s.a) return o;
    s.mode = PM_ONESHOT; s.loop = false; s.mute = s.solo = false;
    {
        std::lock_guard<std::mutex> l(e->m);
        e->voices.clear(); e->playing = false; e->recording = false; e->metro = false; e->silent = false; e->clock = 0;
        for (auto& p : e->pad) p = PadSound();
        for (int k = 0; k < NPAD; k++) { std::fill(e->dl[k].begin(), e->dl[k].end(), 0.0f); e->dlPos[k] = 0; }
        e->verb = Reverb();
        e->pad[0] = s; e->setupFilters();
        e->spawn(0, 1, 0, 0, false);
    }
    std::vector<float> st, blk(512 * 2);
    int quiet = 0; const int64_t maxF = (int64_t)PSR * 40;
    while ((int64_t)st.size() / 2 < maxF) {
        e->render(blk.data(), 512);
        st.insert(st.end(), blk.begin(), blk.end());
        bool done; { std::lock_guard<std::mutex> l(e->m); done = e->voices.empty(); }
        float peak = 0; for (float x : blk) peak = std::max(peak, std::fabs(x));
        quiet = done && peak < 0.0005f ? quiet + 512 : 0;
        if (quiet > PSR / 4) break;   // the voice is over and the echo / room tail has died
    }
    st.resize(std::max<int64_t>(0, (int64_t)st.size() - (int64_t)quiet * 2));   // no silence at the end
    double ratio = (double)PSR / 46875.0;
    int64_t frames = (int64_t)st.size() / 2, n = std::min<int64_t>((int64_t)(frames / ratio), 46875LL * 40);
    o.resize((size_t)std::max<int64_t>(0, n) * 2);
    for (int64_t k = 0; k < n; k++) {
        double x = k * ratio; int64_t j = (int64_t)x; double f = x - j; int64_t j1 = std::min<int64_t>(j + 1, frames - 1);
        float l = (float)(st[j * 2] * (1 - f) + st[j1 * 2] * f), r = (float)(st[j * 2 + 1] * (1 - f) + st[j1 * 2 + 1] * f);
        int v = (int)std::lround(std::clamp((l + r) * 0.5f, -1.0f, 1.0f) * 32767);
        o[(size_t)k * 2] = (uint8_t)(v & 0xFF); o[(size_t)k * 2 + 1] = (uint8_t)((v >> 8) & 0xFF);
    }
    return o;
}
static void Ko2SendPads(const std::vector<int>& pads, bool assign) {
    g_ko.armUntil = 0;
    if (g_ko.step) { Toast("KO II: still sending"); return; }
    if (!Ko2Present()) { Toast("Connect the KO II (USB) first"); return; }
    g_ko.ups.clear();
    for (int i : pads) {
        const Pad& p = g_pad[i];
        if (!p.used || !p.full) continue;
        Ko2Up u; u.pad = i; u.pcm = g_koWithFx ? Ko2PcmFx(i) : Ko2Pcm(p);
        u.name = KoName(p.name);
        if (u.name.empty()) u.name = "pocket " + std::to_string(i + 1);
        if (!u.pcm.empty()) g_ko.ups.push_back(u);
    }
    if (g_ko.ups.empty()) { Toast("No pad with sound to send"); return; }
    g_ko.used.clear(); g_ko.cur = 0; g_ko.sent = 0; g_ko.fails.clear(); g_ko.assigned = 0; g_ko.tries = 0; g_ko.msg = "Connecting...";
    g_ko.log.clear(); KoLog("SEND " + std::to_string(g_ko.ups.size()) + " sounds, assign " + std::to_string(assign));
    g_ko.assign = assign; g_ko.undo = false; g_ko.reading = false; g_ko.active = 0; g_ko.backup.clear();
    g_ko.step = 1;
    KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 });   // FILE_INIT
}
static bool Ko2Busy() { return g_ko.step != 0; }
// one FILE request, waiting for its answer (probe / tools only). ok=false on timeout or rejection.
static std::vector<uint8_t> KoCallBlocking(const std::vector<uint8_t>& raw, bool& ok, std::string& why, double timeout = 4) {
    ok = false;
    { std::lock_guard<std::mutex> l(g_phoneM); g_sysexQ.clear(); }
    KoSend(5, raw, timeout);
    double t0 = GetTime();
    while (GetTime() - t0 < timeout) {
        MidiIoPoll();
        std::vector<std::vector<uint8_t>> sx;
        { std::lock_guard<std::mutex> l(g_phoneM); sx.swap(g_sysexQ); }
        for (auto& f : sx) {
            if (f.size() < 11 || f[1] != 0x00 || f[2] != 0x20 || f[3] != 0x76) continue;
            if (f[5] == 0x33) { why = "KO II error frame: " + std::string(f.begin() + 6, f.end() - 1); return {}; }
            int id = ((f[6] & 0x1F) << 7) | f[7];
            if (id != g_ko.waitId || f[8] != 5 || (f[6] & 0x40)) continue;
            std::vector<uint8_t> pl = Unpack7(&f[10], f.size() - 11);
            if (f[9] != 0) { why = "rejected: " + std::string(pl.begin(), pl.end()); return {}; }
            ok = true; g_ko.waitId = -1;
            return pl;
        }
        WaitTime(0.002);
    }
    why = "timeout";
    return {};
}
static std::string KoMetaGet(int fid, bool& ok, std::string& why) {   // the JSON of a node
    std::string js;
    for (int page = 0; page < 16; page++) {
        std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, fid); be16(r, page);
        std::vector<uint8_t> pl = KoCallBlocking(r, ok, why);
        if (!ok || pl.size() <= 2) break;
        for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i];
        if (pl.back() == 0) break;
    }
    return js;
}
static int JsonInt(const std::string& js, const std::string& key) {   // "key":123 (-1 when missing)
    size_t k = js.find("\"" + key + "\"");
    if (k == std::string::npos) return -1;
    k = js.find(':', k);
    return k == std::string::npos ? -1 : std::atoi(js.c_str() + k + 1);
}
static void Ko2List() {   // read only: FILE_INIT + LIST /sounds
    if (g_ko.step || !Ko2Present()) return;
    g_ko.ups.clear(); g_ko.used.clear(); g_ko.listOnly = true; g_ko.reading = false; g_ko.undo = false; g_ko.msg = "Reading the KO II...";
    g_ko.step = 1;
    KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 });
}
static bool Ko2Armed(int pad) { return GetTime() < g_ko.armUntil && g_ko.armPad == pad; }
static void Ko2Arm(int pad) { g_ko.armUntil = GetTime() + 3; g_ko.armPad = pad; }
static int KoPadFid(int pad) { return g_ko.active + 200 + (pad / GPADS) * 100 + (pad % GPADS) + 1; }   // the KO II's pad node (keys counted top-left first)
static std::string KoUndoPath() { return g_data + "ko2_undo.txt"; }
static std::vector<std::pair<int, std::string>> Ko2LoadUndo() {
    std::vector<std::pair<int, std::string>> v;
    std::string d;
    if (!ReadAllFile(KoUndoPath(), d)) return v;
    std::stringstream ss(d); std::string line;
    while (std::getline(ss, line)) { size_t t = line.find('\t'); if (t != std::string::npos) v.push_back({ std::atoi(line.c_str()), line.substr(t + 1) }); }
    std::stable_partition(v.begin(), v.end(), [](const std::pair<int, std::string>& x) { return x.first > 0; });   // the pads first, then the sounds to delete (-slot)
    return v;
}
static bool Ko2HasUndo() { return !Ko2LoadUndo().empty(); }
static void Ko2UndoWrite(const std::vector<std::pair<int, std::string>>& v) { std::string o; for (auto& x : v) o += std::to_string(x.first) + "\t" + x.second + "\n"; WriteAllFile(KoUndoPath(), o); }
static void Ko2UndoAddPad(int fid, const std::string& js) {   // the oldest settings of a pad stay (UNDO goes back to before Pocket touched it)
    auto v = Ko2LoadUndo();
    for (auto& x : v) if (x.first == fid) return;
    v.push_back({ fid, js }); Ko2UndoWrite(v);
}
static void Ko2UndoAddSlot(int slot) { auto v = Ko2LoadUndo(); for (auto& x : v) if (x.first == -slot) return; v.push_back({ -slot, "delete" }); Ko2UndoWrite(v); }
static void Ko2SaveUndo() {
    auto v = Ko2LoadUndo();
    for (auto& b : g_ko.backup) { bool there = false; for (auto& x : v) there |= x.first == b.first; if (!there) v.push_back(b); }
    for (auto& u : g_ko.ups) v.push_back({ -u.slot, "delete" });   // the sounds Pocket put in: UNDO deletes them too
    std::string o; for (auto& x : v) o += std::to_string(x.first) + "\t" + x.second + "\n";
    WriteAllFile(KoUndoPath(), o);
}
static void Ko2NextOrDone() {
    g_ko.sent++;
    g_ko.cur++;
    if (g_ko.cur < g_ko.ups.size()) {
        Ko2Up& u = g_ko.ups[g_ko.cur];
        char node[16]; snprintf(node, sizeof(node), "%03d.pcm", u.slot);
        std::vector<uint8_t> r = { 0x02, 0x00, 0x05 }; be16(r, u.slot); be16(r, 1000); be32(r, (uint32_t)u.pcm.size());
        for (const char* c = node; *c; c++) r.push_back((uint8_t)*c);
        r.push_back(0);
        g_ko.off = 0; g_ko.page = 0; g_ko.step = 4;
        g_ko.msg = "Sending " + u.name + " to slot " + std::to_string(u.slot) + "...";
        KoSend(5, r, 15);
        return;
    }
    std::string sl; for (auto& u : g_ko.ups) if (!u.failed) sl += (sl.empty() ? "" : ", ") + std::to_string(u.slot);
    std::string failed;
    if (!g_ko.fails.empty()) failed = " | REFUSED " + std::to_string(g_ko.fails.size()) + ": " + g_ko.fails[0] + (g_ko.fails.size() > 1 ? " ..." : "");
    if (g_ko.assign) {
        std::string pads; for (auto& u : g_ko.ups) if (!u.failed) pads += (pads.empty() ? "" : " ") + std::string(1, (char)('A' + u.pad / GPADS)) + kKoLabel[u.pad % GPADS];
        for (auto& u : g_ko.ups) if (u.slot > 0 && !u.failed) { g_koName[u.pad] = u.name; g_koSym[u.pad] = u.slot; }
        int up = 0; for (auto& u : g_ko.ups) up += !u.failed;
        g_ko.msg = std::to_string(up) + " uploaded, " + std::to_string(g_ko.assigned) + " on their KO II pads: " + pads + " (slots " + sl + "). UNDO puts them back" + failed;
    } else g_ko.msg = "Sent " + std::to_string(g_ko.sent) + (g_ko.sent == 1 ? " sound" : " sounds") + " to the KO II: slot " + sl + failed;
    Toast(g_ko.msg, failed.empty() ? 6 : 12);
    KoLog("DONE: " + g_ko.msg); WriteAllFile(g_data + "ko2_log.txt", g_ko.log);
    g_ko.step = 0; g_ko.ups.clear();
}
static void Ko2UndoNext() {
    if (g_ko.undoIdx >= g_ko.undoList.size()) {
        std::remove(KoUndoPath().c_str());
        int np = 0, nd = 0; for (auto& e : g_ko.undoList) (e.first > 0 ? np : nd)++;
        for (auto& e : g_ko.undoList) if (e.first > 0) { int k = e.first - g_ko.active - 200; if (g_ko.active >= 3000 && k >= 1 && k < 400 && (k % 100) >= 1 && (k % 100) <= 12) { int pad = (k / 100) * GPADS + (k % 100) - 1; g_koName[pad].clear(); g_koSym[pad] = -1; } }
        g_ko.msg = "The KO II pads are back as they were (" + std::to_string(np) + ")" + (nd ? ", Pocket's " + std::to_string(nd) + (nd == 1 ? " sound deleted" : " sounds deleted") : std::string());
        Toast(g_ko.msg, 5);
        g_ko.step = 0; g_ko.undo = false; g_ko.undoList.clear();
        return;
    }
    auto& e = g_ko.undoList[g_ko.undoIdx];
    if (e.first < 0) {   // a sound Pocket put in: delete it from the KO II
        std::vector<uint8_t> r = { 0x06 }; be16(r, -e.first);
        g_ko.step = 33;
        g_ko.msg = "Deleting Pocket's sound in slot " + std::to_string(-e.first) + "...";
        KoSend(5, r);
        return;
    }
    std::string set = "{\"sym\":" + std::to_string(std::max(0, JsonInt(e.second, "sym"))) + "}";
    std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, e.first); r.insert(r.end(), set.begin(), set.end()); r.push_back(0);
    g_ko.step = 31;
    KoSend(5, r);
}
static void Ko2Undo() {
    if (g_ko.step) { Toast("KO II: busy"); return; }
    if (!Ko2Present()) { Toast("Connect the KO II (USB) first"); return; }
    g_ko.undoList = Ko2LoadUndo(); g_ko.undoIdx = 0;
    if (g_ko.undoList.empty()) { Toast("Nothing to undo on the KO II"); return; }
    g_ko.undo = true; g_ko.reading = false; g_ko.ups.clear(); g_ko.active = 0; g_ko.msg = "Putting the KO II pads back...";
    g_ko.step = 1;
    KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 });
}
// a WAV (16-bit) from the KO II's samples
static bool WriteWav16(const std::string& path, const uint8_t* pcm, size_t bytes, int rate, int ch) {
    std::string w = "RIFF";
    auto u32 = [&](uint32_t x) { for (int k = 0; k < 4; k++) w += (char)((x >> (8 * k)) & 0xFF); };
    auto u16 = [&](uint16_t x) { w += (char)(x & 0xFF); w += (char)(x >> 8); };
    u32((uint32_t)(36 + bytes)); w += "WAVEfmt "; u32(16); u16(1); u16((uint16_t)ch); u32((uint32_t)rate); u32((uint32_t)(rate * ch * 2)); u16((uint16_t)(ch * 2)); u16(16);
    w += "data"; u32((uint32_t)bytes); w.append((const char*)pcm, bytes);
    return WriteAllFile(path, w);
}
static void Ko2ReadDone() {
    int named = 0, brought = 0;
    for (int i = g_ko.readFrom; i < g_ko.readTo; i++) {
        auto& in = g_ko.info[i];
        g_koSym[i] = in.sym;
        g_koName[i] = in.sym > 0 ? g_ko.symName[in.sym] : std::string();
        named += in.sym > 0;
        if (!g_ko.bring || in.sym <= 0 || !g_ko.symPcm.count(in.sym)) continue;
        const std::vector<uint8_t>& pcm = g_ko.symPcm[in.sym];
        int ch = g_ko.symCh[in.sym], rate = g_ko.symRate[in.sym];
        int64_t frames = (int64_t)pcm.size() / (2 * ch);
        int64_t a = std::clamp<int64_t>(in.a, 0, frames), b = in.b > in.a ? std::min<int64_t>(in.b, frames) : frames;
        if (b - a < 16) continue;
        std::error_code ec; std::filesystem::create_directories(g_data + "media/ko2", ec);
        std::string nm = SafeName(g_koName[i]); if (nm.empty()) nm = std::to_string(in.sym);
        std::string key = kKoLabel[i % GPADS]; if (key == ".") key = "dot";
        std::string path = g_data + "media/ko2/KO " + std::string(1, (char)('A' + i / GPADS)) + key + " " + nm + ".wav";
        if (!WriteWav16(path, pcm.data() + a * 2 * ch, (size_t)(b - a) * 2 * ch, rate, ch)) continue;
        if (g_pad[i].used) ClearPad(i);
        g_saved[i] = { true, 0.0, (double)(b - a) / rate, 0, false };   // the whole cut, as the KO II plays it
        StartLoad(i, path);
        brought++;
    }
    if (g_ko.bring) g_ko.msg = brought ? "Brought " + std::to_string(brought) + " KO II pads into group " + std::string(1, (char)('A' + g_ko.readFrom / GPADS)) : "That KO II group has no sounds";
    else g_ko.msg = "KO II pad names: " + std::to_string(named) + " pads with a sound";
    Toast(g_ko.msg, 5);
    if (brought) Dirty();
    g_ko.reading = g_ko.bring = false; g_ko.symPcm.clear(); g_ko.step = 0;
}
static void Ko2Read(int from, int to, bool bring) {   // the pads [from, to): their names (and with bring: their sounds into the Pocket pads)
    if (g_ko.step) { Toast("KO II: busy"); return; }
    if (!Ko2Present()) { Toast("Connect the KO II (USB) first"); return; }
    g_ko.armUntil = 0; g_ko.ups.clear(); g_ko.undo = false; g_ko.assign = false; g_ko.listOnly = false;
    g_ko.reading = true; g_ko.bring = bring; g_ko.readFrom = from; g_ko.readTo = to; g_ko.active = 0;
    g_ko.symName.clear(); g_ko.symRate.clear(); g_ko.symCh.clear(); g_ko.symPcm.clear();
    g_ko.msg = "Reading the KO II pads...";
    g_ko.step = 1;
    KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 });
}
static void Ko2SetGroup(int g) { g_ko.wantGroup = g; }   // sent when the KO II is free (Ko2Step)
static void SetGroup(int g, bool user) {
    if (g < 0 || g >= NGROUP || g == g_group) return;
    g_group = g; Dirty();
    { std::lock_guard<std::mutex> l(g_eng.m); g_groupAt = g_eng.clock; }
    if (user && g_koLeadGroup && Ko2Present()) Ko2SetGroup(g);
}
static float Ko2Progress() {
    if (g_ko.reading) {
        if (g_ko.step == 62) return 0.1f * (g_ko.readAt - g_ko.readFrom) / std::max(1, g_ko.readTo - g_ko.readFrom);
        float per = 0.9f / std::max<size_t>(1, g_ko.syms.size());
        float in = g_ko.getNeed ? (float)g_ko.getData.size() / g_ko.getNeed : 0;
        return 0.1f + per * (g_ko.si + std::clamp(in, 0.0f, 1.0f));
    }
    if (g_ko.undo) return g_ko.undoList.empty() ? 0 : (float)g_ko.undoIdx / g_ko.undoList.size();
    if (g_ko.ups.empty()) return 0;
    size_t c = std::min(g_ko.cur, g_ko.ups.size() - 1);
    return (g_ko.cur + (g_ko.ups[c].pcm.empty() ? 0.0f : (float)g_ko.off / g_ko.ups[c].pcm.size())) / g_ko.ups.size();
}
static void Ko2Step() {
    // replies
    std::vector<std::vector<uint8_t>> sx;
    { std::lock_guard<std::mutex> l(g_phoneM); sx.swap(g_sysexQ); }
    if (!g_ko.step) {
        if (g_ko.wantGroup >= 0 && Ko2Present()) { g_ko.step = 50; KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }); }
        return;
    }
    for (auto& f : sx) {
        if (f.size() < 6 || f[1] != 0x00 || f[2] != 0x20 || f[3] != 0x76) continue;
        if (f[5] == 0x33) {   // a firmware error / debug frame: stop everything
            std::string t; for (size_t i = 6; i + 1 < f.size(); i++) t += (char)f[i];
            KoFail("the KO II reported an error (" + t + "). Turn it off and on before trying again.");
            return;
        }
        if (f.size() < 11 || f[5] != 0x40) continue;
        int id = ((f[6] & 0x1F) << 7) | f[7];
        if (id != g_ko.waitId || f[8] != g_ko.waitCmd || !(f[6] & 0x20) || (f[6] & 0x40)) continue;
        int status = f[9];
        std::vector<uint8_t> pl = Unpack7(&f[10], f.size() - 11);
        g_ko.waitId = -1;
        if (g_ko.step != 4 || status != 0 || g_ko.page <= 1) {
            std::string txt; for (size_t i = 0; i < pl.size() && i < 160; i++) txt += pl[i] >= 32 && pl[i] < 127 ? (char)pl[i] : '.';
            KoLog("< step " + std::to_string(g_ko.step) + " status " + std::to_string(status) + ": " + KoHex(pl, 16) + "| " + txt);
        }
        if (status != 0 && g_ko.step == 33) { g_ko.undoIdx++; Ko2UndoNext(); break; }   // that sound is not there any more
        if (status != 0 && g_ko.step == 8 && g_ko.cur < g_ko.ups.size() && !g_ko.ups[g_ko.cur].renamed) {   // the name refused: a short one, and on with the pad
            Ko2Up& u = g_ko.ups[g_ko.cur];
            u.renamed = true; u.name = "pocket " + std::to_string(u.slot);
            KoLog("name refused: trying '" + u.name + "'");
            std::string js = "{\"samplerate\":46875,\"channels\":1,\"format\":\"s16\",\"name\":\"" + u.name + "\"}";
            std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, u.slot); r.insert(r.end(), js.begin(), js.end()); r.push_back(0);
            KoSend(5, r);
            break;
        }
        if (status != 0 && g_ko.cur < g_ko.ups.size() && !g_ko.undo && !g_ko.reading && g_ko.step >= 3 && g_ko.step <= 11) {
            std::string why(pl.begin(), pl.end());
            Ko2Up& u = g_ko.ups[g_ko.cur];
            static const char* what[12] = { "", "", "", "opening the file", "sending it", "closing it", "", "the restart", "its name", "reading the pad", "putting it on the pad", "checking the pad" };
            u.failed = g_ko.step < 7;   // refused while uploading: it is not on the KO II
            g_ko.fails.push_back(std::string(1, (char)('A' + u.pad / GPADS)) + kKoLabel[u.pad % GPADS] + " " + u.name + ": " + what[g_ko.step] + " (" + why + ", " + std::to_string(u.pcm.size()) + " bytes, slot " + std::to_string(u.slot) + ")");
            g_ko.step = 41; KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 });   // a new FILE session, then the next sound
            break;
        }
        if (status != 0) { std::string why(pl.begin(), pl.end()); KoFail("the KO II said no (" + why + ")"); return; }
        switch (g_ko.step) {
        case 1: {   // FILE_INIT -> the page size; then list /sounds
            if (pl.size() >= 5) { uint32_t chunk = ((uint32_t)pl[1] << 24) | ((uint32_t)pl[2] << 16) | ((uint32_t)pl[3] << 8) | pl[4];
                int body = (int)chunk - 6, avail = body - 1 - 11; g_ko.putBytes = avail > 11 ? std::max(1, avail - avail / 8) : 433; }
            if (g_ko.undo) { if (g_ko.active == 0) { g_ko.step = 34; std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, 2000); be16(r, 0); KoSend(5, r); break; } Ko2UndoNext(); break; }
            if (g_ko.reading) { g_ko.step = 51; std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, 2000); be16(r, 0); KoSend(5, r); break; }
            if (g_ko.assign && g_ko.active == 0) {   // which project is open on the KO II
                g_ko.step = 15;
                std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, 2000); be16(r, 0); KoSend(5, r);
                break;
            }
            g_ko.step = 2; g_ko.listPage = 0;
            std::vector<uint8_t> r = { 0x04 }; be16(r, 0); be16(r, 1000); KoSend(5, r);
            break;
        }
        case 15: {
            std::string js; for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i];
            g_ko.active = JsonInt(js, "active");
            if (g_ko.active < 3000) { KoFail("no project is open on the KO II"); return; }
            g_ko.step = 2; g_ko.listPage = 0;
            std::vector<uint8_t> r = { 0x04 }; be16(r, 0); be16(r, 1000); KoSend(5, r);
            break;
        }
        case 9: {   // the pad's settings before (kept for UNDO), then its new sound
            Ko2Up& u = g_ko.ups[g_ko.cur];
            std::string js; for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i];
            g_ko.backup.push_back({ KoPadFid(u.pad), js });
            Ko2UndoAddPad(KoPadFid(u.pad), js);
            std::string set = "{\"sym\":" + std::to_string(u.slot) + "}";
            std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, KoPadFid(u.pad)); r.insert(r.end(), set.begin(), set.end()); r.push_back(0);
            g_ko.step = 10;
            KoSend(5, r);
            break;
        }
        case 10: {   // read the pad back: is the sound on it?
            g_ko.step = 11;
            std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, KoPadFid(g_ko.ups[g_ko.cur].pad)); be16(r, 0); KoSend(5, r);
            break;
        }
        case 11: {
            Ko2Up& u = g_ko.ups[g_ko.cur];
            std::string js; for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i];
            int sym = JsonInt(js, "sym");
            if (sym == u.slot) { g_ko.assigned++; g_ko.tries = 0; Ko2NextOrDone(); break; }
            if (g_ko.tries++ < 2) {   // again
                KoLog("pad " + std::to_string(KoPadFid(u.pad)) + " still has sound " + std::to_string(sym) + ": setting it again");
                std::string set = "{\"sym\":" + std::to_string(u.slot) + "}";
                std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, KoPadFid(u.pad)); r.insert(r.end(), set.begin(), set.end()); r.push_back(0);
                g_ko.step = 10; KoSend(5, r);
                break;
            }
            g_ko.tries = 0;
            g_ko.fails.push_back(std::string(1, (char)('A' + u.pad / GPADS)) + kKoLabel[u.pad % GPADS] + " " + u.name + ": uploaded to slot " + std::to_string(u.slot) + " but the KO II pad kept sound " + std::to_string(sym));
            Ko2NextOrDone();
            break;
        }
        case 31: {   // UNDO: the old sound back on the pad, then its old settings
            const std::string& js = g_ko.undoList[g_ko.undoIdx].second;
            std::string rest = js;
            size_t k = rest.find("\"sym\"");
            if (k != std::string::npos) { size_t e = rest.find(',', k); if (e != std::string::npos) rest.erase(k, e - k + 1); else rest = "{}"; }
            if (rest == "{}" || rest.size() < 3) { g_ko.undoIdx++; Ko2UndoNext(); break; }
            std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, g_ko.undoList[g_ko.undoIdx].first); r.insert(r.end(), rest.begin(), rest.end()); r.push_back(0);
            g_ko.step = 32;
            KoSend(5, r);
            break;
        }
        case 32: g_ko.undoIdx++; Ko2UndoNext(); break;
        case 33: g_ko.undoIdx++; Ko2UndoNext(); break;
        case 41: g_ko.sent--; Ko2NextOrDone(); break;   // after a refused sound
        case 34: { std::string js; for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i]; g_ko.active = std::max(0, JsonInt(js, "active")); Ko2UndoNext(); break; }
        case 50: { g_ko.step = 51; std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, 2000); be16(r, 0); KoSend(5, r); break; }   // a group change: FILE_INIT done
        case 51: {   // the open project: then the group to show, or the pads to read
            std::string js; for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i];
            g_ko.active = JsonInt(js, "active");
            if (g_ko.active < 3000) { KoFail("no project is open on the KO II"); return; }
            if (g_ko.wantGroup >= 0 && !g_ko.reading) {   // the group node of the project: {"active": group}
                std::string set = "{\"active\":" + std::to_string(g_ko.active + 200 + g_ko.wantGroup * 100) + "}";
                std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, g_ko.active + 100); r.insert(r.end(), set.begin(), set.end()); r.push_back(0);
                g_ko.step = 52; g_ko.wantGroup = -1;
                KoSend(5, r);
                break;
            }
            g_ko.readAt = g_ko.readFrom;
            g_ko.step = 62;
            std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, KoPadFid(g_ko.readAt)); be16(r, 0); KoSend(5, r);
            break;
        }
        case 52: g_ko.step = 0; break;
        case 62: {   // one pad: its sound slot and its trim
            std::string js; for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i];
            auto& in = g_ko.info[g_ko.readAt];
            in.sym = std::max(0, JsonInt(js, "sym")); in.a = std::max(0, JsonInt(js, "sample.start")); in.b = JsonInt(js, "sample.end");
            g_ko.msg = "Reading KO II pad " + std::string(1, (char)('A' + g_ko.readAt / GPADS)) + kKoLabel[g_ko.readAt % GPADS] + "...";
            if (++g_ko.readAt < g_ko.readTo) {
                std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, KoPadFid(g_ko.readAt)); be16(r, 0); KoSend(5, r);
                break;
            }
            g_ko.syms.clear();
            for (int i = g_ko.readFrom; i < g_ko.readTo; i++) { int y = g_ko.info[i].sym; if (y > 0 && std::find(g_ko.syms.begin(), g_ko.syms.end(), y) == g_ko.syms.end()) g_ko.syms.push_back(y); }
            g_ko.si = 0;
            if (g_ko.syms.empty()) { Ko2ReadDone(); break; }
            g_ko.step = 63;
            std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, g_ko.syms[0]); be16(r, 0); KoSend(5, r);
            break;
        }
        case 63: {   // one sound: its name, rate, channels; then (BRING) its samples
            int y = g_ko.syms[g_ko.si];
            std::string js; for (size_t i = 2; i < pl.size() && pl[i]; i++) js += (char)pl[i];
            std::string nm; size_t k = js.find("\"name\":\"");
            if (k != std::string::npos) { k += 8; while (k < js.size() && js[k] != '"') nm += js[k++]; }
            g_ko.symName[y] = nm;   // "" for sounds recorded on the KO II
            int rate = JsonInt(js, "samplerate"), ch = JsonInt(js, "channels");
            g_ko.symRate[y] = rate > 0 ? rate : 46875; g_ko.symCh[y] = ch == 2 ? 2 : 1;
            if (g_ko.bring) {
                g_ko.step = 64; g_ko.msg = "Bringing sound " + std::to_string(y) + " " + g_ko.symName[y] + "...";
                std::vector<uint8_t> r = { 0x03, 0x00 }; be16(r, y); be32(r, 0); KoSend(5, r);
                break;
            }
            if (++g_ko.si < g_ko.syms.size()) { std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, g_ko.syms[g_ko.si]); be16(r, 0); KoSend(5, r); break; }
            Ko2ReadDone();
            break;
        }
        case 64: {   // GET open: its size; only what the pads use is read (from the start)
            int y = g_ko.syms[g_ko.si];
            g_ko.getSize = pl.size() >= 7 ? ((uint32_t)pl[3] << 24) | ((uint32_t)pl[4] << 16) | ((uint32_t)pl[5] << 8) | pl[6] : 0;
            int64_t endF = 0; bool whole = false;
            for (int i = g_ko.readFrom; i < g_ko.readTo; i++) if (g_ko.info[i].sym == y) { if (g_ko.info[i].b > g_ko.info[i].a) endF = std::max(endF, g_ko.info[i].b); else whole = true; }
            int64_t fb = 2LL * g_ko.symCh[y];
            int64_t need = whole ? (int64_t)g_ko.getSize : std::min<int64_t>(g_ko.getSize, endF * fb);
            need = std::min<int64_t>(need, (int64_t)g_ko.symRate[y] * 40 * fb);   // 40 s at most
            g_ko.getNeed = (uint32_t)std::max<int64_t>(0, need);
            g_ko.getData.clear(); g_ko.getPage = 0;
            if (g_ko.getNeed == 0) { g_ko.step = 66; KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }); break; }
            g_ko.step = 65;
            std::vector<uint8_t> r = { 0x03, 0x01 }; be16(r, 0); KoSend(5, r);
            break;
        }
        case 65: {   // GET data: page by page (324 bytes)
            if (pl.size() <= 2) { g_ko.getNeed = (uint32_t)g_ko.getData.size(); }
            else g_ko.getData.insert(g_ko.getData.end(), pl.begin() + 2, pl.end());
            if (g_ko.getData.size() < g_ko.getNeed) {
                g_ko.getPage++;
                std::vector<uint8_t> r = { 0x03, 0x01 }; be16(r, g_ko.getPage); KoSend(5, r);
                break;
            }
            g_ko.getData.resize(g_ko.getNeed);
            g_ko.symPcm[g_ko.syms[g_ko.si]] = std::move(g_ko.getData); g_ko.getData.clear();
            g_ko.step = 66;
            KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 });   // a new FILE session for the next sound
            break;
        }
        case 66:
            if (++g_ko.si < g_ko.syms.size()) { g_ko.step = 63; std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, g_ko.syms[g_ko.si]); be16(r, 0); KoSend(5, r); break; }
            Ko2ReadDone();
            break;
        case 2: {   // LIST /sounds, page by page
            if (pl.size() > 2) {
                for (size_t o = 2; o + 7 <= pl.size();) {
                    int fid = (pl[o] << 8) | pl[o + 1];
                    size_t e = o + 7; while (e < pl.size() && pl[e] != 0) e++;
                    if (fid >= 1 && fid <= 999) g_ko.used.push_back(fid);
                    o = e + 1;
                }
                g_ko.listPage++;
                std::vector<uint8_t> r = { 0x04 }; be16(r, g_ko.listPage); be16(r, 1000); KoSend(5, r);
                break;
            }
            if (g_ko.listOnly) {
                g_ko.msg = "The KO II has " + std::to_string(g_ko.used.size()) + " sounds";
                if (!g_ko.used.empty()) g_ko.msg += " (slots " + std::to_string(g_ko.used.front()) + " to " + std::to_string(g_ko.used.back()) + ")";
                g_ko.step = 0; g_ko.listOnly = false;
                break;
            }
            // free slots for every pad, from the first free one
            int slot = 1;
            for (auto& u : g_ko.ups) {
                while (slot <= 999 && std::find(g_ko.used.begin(), g_ko.used.end(), slot) != g_ko.used.end()) slot++;
                if (slot > 999) { KoFail("no free sound slots on the KO II"); return; }
                u.slot = slot++;
            }
            g_ko.cur = 0;
            g_ko.step = 3;
            [[fallthrough]];
        }
        case 3: {   // PUT open: a new file in a free slot
            if (g_ko.cur >= g_ko.ups.size()) break;
            Ko2Up& u = g_ko.ups[g_ko.cur];
            char node[16]; snprintf(node, sizeof(node), "%03d.pcm", u.slot);
            std::vector<uint8_t> r = { 0x02, 0x00, 0x05 }; be16(r, u.slot); be16(r, 1000); be32(r, (uint32_t)u.pcm.size());
            for (const char* c = node; *c; c++) r.push_back((uint8_t)*c);
            r.push_back(0);
            g_ko.off = 0; g_ko.page = 0; g_ko.step = 4;
            g_ko.msg = "Sending " + u.name + " to slot " + std::to_string(u.slot) + "...";
            KoSend(5, r, 15);
            break;
        }
        case 4: {   // PUT data pages, then an empty page = the end
            Ko2Up& u = g_ko.ups[g_ko.cur];
            std::vector<uint8_t> r = { 0x02, 0x01 }; be16(r, g_ko.page);
            if (g_ko.off < u.pcm.size()) {
                size_t n = std::min<size_t>(g_ko.putBytes, u.pcm.size() - g_ko.off);
                r.insert(r.end(), u.pcm.begin() + g_ko.off, u.pcm.begin() + g_ko.off + n);
                g_ko.off += n;
            } else g_ko.step = 5;
            g_ko.page++;
            KoSend(5, r, 15);
            break;
        }
        case 5:     // the file is closed: a short wait, then FILE_INIT again (done below by the timer)
            g_ko.step = 6; g_ko.waitUntil = GetTime() + 0.06;
            break;
        case 7: {   // FILE_INIT done: the sound is there (UNDO knows it now); its metadata (name, rate, mono, 16-bit)
            Ko2Up& u = g_ko.ups[g_ko.cur];
            Ko2UndoAddSlot(u.slot);
            std::string js = "{\"samplerate\":46875,\"channels\":1,\"format\":\"s16\",\"name\":\"";
            for (char c : u.name) js += (c == '"' || c == '\\') ? '_' : c;
            js += "\"}";
            std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, u.slot);
            r.insert(r.end(), js.begin(), js.end()); r.push_back(0);
            g_ko.step = 8;
            KoSend(5, r);
            break;
        }
        case 8:     // the sound is in its slot: on its KO II pad too, or the next one
            if (g_ko.assign) {
                g_ko.step = 9;
                std::vector<uint8_t> r = { 0x07, 0x02 }; be16(r, KoPadFid(g_ko.ups[g_ko.cur].pad)); be16(r, 0); KoSend(5, r);
            } else Ko2NextOrDone();
            break;
        }
        break;
    }
    if (g_ko.step == 6 && GetTime() >= g_ko.waitUntil) { g_ko.step = 7; KoSend(5, { 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }); }

    if (g_ko.step && g_ko.waitId >= 0 && GetTime() - g_ko.sentAt > g_ko.timeout) KoFail("no answer from the KO II (is it on, with the USB cable?)");
}
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
// ---- a made-up KO II for the self test: answers FILE requests like the real one (as documented)
struct FakeKo { bool refuseNames = false; std::vector<std::string> names; std::map<int, int> padSym; bool ignoreSet = false; int refuseFid = -1; std::vector<int> deleted; int getPages = 0; std::vector<std::string> notes; std::vector<std::pair<int, std::string>> sets; std::vector<int> used = { 1, 2, 3, 5 }; int openFid = -1; uint32_t openSize = 0; std::vector<uint8_t> got; std::vector<std::pair<int, std::string>> files; int pages = 0; std::string meta; bool badFrame = false; };
static FakeKo g_fk;
static bool FakeKoSend(const uint8_t* d, int n) {
    if (n == 3 && ((d[0] & 0xF0) == 0x90 || (d[0] & 0xF0) == 0x80)) { g_fk.notes.push_back(std::string((d[0] & 0xF0) == 0x90 ? "on " : "off ") + std::to_string(d[1])); return true; }
    if (n < 11 || d[0] != 0xF0 || d[n - 1] != 0xF7 || d[1] != 0 || d[2] != 0x20 || d[3] != 0x76 || d[4] != 0x33 || d[5] != 0x40 || !(d[6] & 0x40)) { if (n > 3) g_fk.badFrame = true; return true; }
    int cmd = d[8];
    std::vector<uint8_t> rq = Unpack7(d + 9, (size_t)(n - 10)), pl;
    uint8_t status = 0;
    if (cmd == 5 && rq.size() > 4 && rq[0] == 0x02 && rq[1] == 0x00 && ((rq[3] << 8) | rq[4]) == g_fk.refuseFid) { status = 1; const char* e = "invalid length"; pl.assign(e, e + strlen(e)); }
    else if (cmd == 5 && rq.size() > 5 && rq[0] == 0x07 && rq[1] == 0x01 && ((rq[2] << 8) | rq[3]) < 1000) {   // a sound's name: 16 characters at most
        std::string js(rq.begin() + 4, rq.end() - 1); size_t k = js.find("\"name\":\""); std::string nm = k == std::string::npos ? "" : js.substr(k + 8, js.find('"', k + 8) - k - 8);
        g_fk.names.push_back(nm);
        if (nm.size() > 16 || (g_fk.refuseNames && nm.rfind("pocket ", 0) != 0)) { status = 1; const char* e = "invalid length"; pl.assign(e, e + strlen(e)); }
        else g_fk.meta = js;
    }
    else if (cmd == 5 && !rq.empty()) {
        if (rq[0] == 0x01) pl = { 0x0C, 0x00, 0x00, 0x02, 0x00 };   // FILE_INIT: chunk 512
        else if (rq[0] == 0x04) {   // LIST
            int page = (rq[1] << 8) | rq[2];
            be16(pl, page);
            if (page == 0) for (int f : g_fk.used) { be16(pl, f); pl.push_back(0x05); be32(pl, 1000); const char* nm = "factory"; for (const char* c = nm; *c; c++) pl.push_back((uint8_t)*c); pl.push_back(0); }
        } else if (rq[0] == 0x02 && rq[1] == 0x00) {   // PUT open
            g_fk.openFid = (rq[3] << 8) | rq[4]; g_fk.openSize = ((uint32_t)rq[7] << 24) | ((uint32_t)rq[8] << 16) | ((uint32_t)rq[9] << 8) | rq[10];
            g_fk.got.clear(); g_fk.pages = 0;
            be16(pl, g_fk.openFid);
        } else if (rq[0] == 0x02 && rq[1] == 0x01) {   // PUT data
            int page = (rq[2] << 8) | rq[3];
            if (page != g_fk.pages) g_fk.badFrame = true;
            g_fk.pages++;
            if (rq.size() > 4) g_fk.got.insert(g_fk.got.end(), rq.begin() + 4, rq.end());
            else g_fk.files.push_back({ g_fk.openFid, g_fk.got.size() == g_fk.openSize ? "ok" : "WRONG SIZE" });
            be16(pl, page);
        } else if (rq[0] == 0x03 && rq[1] == 0x00) {   // GET open: 1 s of a sound
            be16(pl, 1); pl.push_back(0); be32(pl, 93750); const char* nm = "600.pcm"; for (const char* c = nm; *c; c++) pl.push_back((uint8_t)*c); pl.push_back(0);
            g_fk.getPages = 0;
        } else if (rq[0] == 0x03 && rq[1] == 0x01) {   // GET data: 324 bytes a page (a falling tone)
            int page = (rq[2] << 8) | rq[3];
            be16(pl, page); g_fk.getPages++;
            for (int i = 0; i < 162; i++) { int fr = page * 162 + i; int16_t v = (int16_t)(std::sin(fr * 0.05) * 20000 * std::exp(-fr / 20000.0)); pl.push_back((uint8_t)(v & 0xFF)); pl.push_back((uint8_t)((v >> 8) & 0xFF)); }
        } else if (rq[0] == 0x06) {   // DELETE
            g_fk.deleted.push_back((rq[1] << 8) | rq[2]);
        } else if (rq[0] == 0x07 && rq[1] == 0x01) {
            int fid = (rq[2] << 8) | rq[3];
            std::string js(rq.begin() + 4, rq.end() - 1);
            if (fid < 1000) g_fk.meta = js; else { g_fk.sets.push_back({ fid, js }); int y = JsonInt(js, "sym"); if (y >= 0 && !g_fk.ignoreSet) g_fk.padSym[fid] = y; }
        } else if (rq[0] == 0x07 && rq[1] == 0x02) {   // metadata get
            int fid = (rq[2] << 8) | rq[3];
            be16(pl, 0);
            std::string js = fid == 2000 ? "{\"active\":3000}" : fid == 3100 ? "{\"active\":3200}" : fid < 1000 ? "{\"channels\":1,\"samplerate\":46875,\"format\":\"s16\",\"name\":\"fake kick\"}"
                           : g_fk.padSym.count(fid) ? "{\"sym\":" + std::to_string(g_fk.padSym[fid]) + ",\"sound.playmode\":\"oneshot\"}"
                           : fid % 100 > 6 ? "{\"sym\":0}" : "{\"sym\":600,\"sound.playmode\":\"oneshot\",\"envelope.release\":255,\"sample.start\":" + std::to_string((fid % 100 - 1) * 4000) + ",\"sample.end\":" + std::to_string((fid % 100) * 4000) + "}";
            pl.insert(pl.end(), js.begin(), js.end()); pl.push_back(0);
        }
    }
    std::vector<uint8_t> f = { 0xF0, 0x00, 0x20, 0x76, 0x33, 0x40, (uint8_t)(0x20 | (d[6] & 0x1F)), d[7], (uint8_t)cmd, status };
    std::vector<uint8_t> pk = Pack7(pl);
    f.insert(f.end(), pk.begin(), pk.end()); f.push_back(0xF7);
    MidiIoReceive(f.data(), (int)f.size());
    return true;
}
#endif
// the clock, when Pocket leads (PC / phone: a thread with ~1 ms timing; the web: pocket.js schedules it)
#if !defined(PLATFORM_WEB)
static std::atomic<bool> g_clockRun{ false };
static std::thread g_clockThread;
static void ClockLeadLoop() {
    bool was = false; int64_t sent = 0; double freeT0 = HostTime(); int64_t freeSent = 0;
    while (g_clockRun) {
        bool playing = g_songPlaying;
        double bpm = std::max(20.0, (double)g_songBpm), now = HostTime();
        if (playing && !was) { uint8_t m = 0xFA; MidiSend(&m, 1); sent = 0; }
        if (!playing && was) { uint8_t m = 0xFC; MidiSend(&m, 1); freeT0 = now; freeSent = 0; }
        was = playing;
        int64_t due;
        if (playing) {
            double beat = (g_songSamples + (now - g_songStamp) * PSR) / (PSR * 60.0 / bpm);
            due = (int64_t)std::floor(beat * 24) + 1;
            if (due - sent > 48) sent = due - 1;   // jumped (new pattern, tempo): do not flood
            while (sent < due) { uint8_t m = 0xF8; MidiSend(&m, 1); sent++; }
        } else {   // stopped: the clock keeps the tempo running
            due = (int64_t)std::floor((now - freeT0) * bpm / 60.0 * 24) + 1;
            if (due - freeSent > 48) freeSent = due - 1;
            while (freeSent < due) { uint8_t m = 0xF8; MidiSend(&m, 1); freeSent++; }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
static void ClockLead(bool on) {
    if (on && !g_clockRun) { g_clockRun = true; g_clockThread = std::thread(ClockLeadLoop); }
    if (!on && g_clockRun) { g_clockRun = false; if (g_clockThread.joinable()) g_clockThread.join(); }
}
#else
static void ClockLead(bool) {}
#endif
// following the KO II's clock: tempo from the ticks, start / stop, the beat kept in line
static std::vector<double> g_tickT;
static int64_t g_ticks = 0;
static double g_clkBpm = 0;
static void ClockFollow(const std::vector<ClockEvt>& q) {
    for (auto& c : q) {
        if (c.b == 0xFA || c.b == 0xFB) {
            std::lock_guard<std::mutex> l(g_eng.m);
            if (c.b == 0xFA) { g_eng.pos = 0; g_eng.pass = 0; g_eng.chainPos = 0; g_eng.songEnded = false; g_ticks = 0; if (g_eng.songMode && !g_eng.chain.empty()) g_eng.cur = g_eng.chain[0]; }
            g_eng.playing = true;
        } else if (c.b == 0xFC) {
            std::lock_guard<std::mutex> l(g_eng.m);
            g_eng.playing = false; g_eng.recording = false;
            for (int i = 0; i < NPAD; i++) { g_eng.latched[i] = false; g_eng.looping[i] = false; g_eng.release(i, 0); }
        } else {
            g_ticks++;
            g_tickT.push_back(c.t);
            if (g_tickT.size() > 97) g_tickT.erase(g_tickT.begin());
            if (g_tickT.size() >= 25) {
                size_t k = std::min<size_t>(g_tickT.size() - 1, 96);
                double per = (g_tickT.back() - g_tickT[g_tickT.size() - 1 - k]) / k;
                if (per > 0.0005) {
                    double bpm = 60.0 / (per * 24);
                    g_clkBpm = g_clkBpm > 0 ? g_clkBpm * 0.85 + bpm * 0.15 : bpm;
                    double cur; { std::lock_guard<std::mutex> l(g_eng.m); cur = g_eng.bpm; }
                    double want = std::round(g_clkBpm * 10) / 10;
                    if (std::fabs(want - cur) >= 0.3 && want >= 30 && want <= 300) { SetTempo(want); TempoChanged(); }
                }
            }
            if (g_ticks % 24 == 0) {   // every beat: keep Pocket's loop on the KO II's beat
                std::lock_guard<std::mutex> l(g_eng.m);
                if (g_eng.playing) {
                    int64_t L = g_eng.loopLen(), bl = g_eng.beatLen();
                    int64_t expect = (((g_ticks / 24) * bl) + (int64_t)((HostTime() - c.t) * PSR)) % std::max<int64_t>(1, L);
                    int64_t diff = g_eng.pos - expect;
                    if (diff > L / 2) diff -= L; if (diff < -L / 2) diff += L;
                    if (std::llabs(diff) > PSR / 80) g_eng.pos = expect;
                }
            }
        }
    }
}

// ---------------------------------------------------------------- the phone, every frame
static void AddCameraPad(int target, bool fromProject) {
    if (target < 0) for (int i = 0; i < NPAD; i++) if (!g_pad[i].used) { target = i; break; }
    if (target < 0) { Toast("All 48 pads are full"); return; }
    if (g_camPad >= 0 && g_camPad != target) ClearPad(g_camPad);   // one camera pad
    if (!fromProject && g_pad[target].used) { PadLook keep = g_pad[target].look; ClearPad(target); g_pad[target].look = keep; }
    Pad& p = g_pad[target];
    p.used = true; p.path = "camera:"; p.name = "CAMERA"; p.cam = true; p.placeBox = !fromProject;
    g_camPad = target;
    StartCamera(g_camFront);
    PushPad(target);
    if (!fromProject) { Toast("LIVE CAMERA on pad " + std::to_string(target + 1) + ": tap it to show the camera"); Dirty(); }
}
// one clip into many pads: a pad for each hit (the empty pads), all from the same sound
static void AutoChop(int src) {
    Pad& s = g_pad[src];
    if (!s.full) { Toast("Auto-chop needs a clip with sound"); return; }
    std::vector<MidiNote> notes = DetectOnsets(*s.full, 0, 0.6f, 0.09);
    std::vector<double> t;
    for (auto& n : notes) t.push_back(n.t);
    if (t.size() < 2) { Toast("No clear hits in this clip"); return; }
    std::vector<int> freePads;
    for (int i = 0; i < NPAD; i++) if (!g_pad[i].used && i != src) freePads.push_back(i);
    if (freePads.empty()) { Toast("No empty pads left"); return; }
    double total = s.full->frames / (double)PSR;
    int made = 0;
    for (size_t k = 0; k < t.size() && made < (int)freePads.size(); k++) {
        double a = t[k], b = k + 1 < t.size() ? t[k + 1] : total;
        b = std::min({ b, a + 1.5, total });
        if (b - a < 0.08) continue;
        int d = freePads[made++];
        Pad& p = g_pad[d];
        p.used = true; p.path = s.path; p.name = s.name + " " + std::to_string(made);
        p.mi = s.mi; p.full = s.full; p.in = a; p.out = b;
        p.root = s.root; p.cents = s.cents;
        { auto sl = Slice(*s.full, a, b); double f = 0; int n = DetectPitch(*sl, &f); if (n >= 12 && n <= 108 && f > 0) { p.root = n; p.cents = (float)(1200 * std::log2(f / (440 * std::pow(2.0, (n - 69) / 12.0)))); } }
        p.tune = s.tune; p.inTune = s.inTune; p.look = s.look; p.snd = s.snd; p.snd.mute = p.snd.solo = false;
        if (!s.pic.empty()) { p.placeBox = true; StartPicture(d, s.pic); }
        else if (s.mi.hasV && !IsPicture(s.path)) { p.placeBox = true; ReloadFrames(d); }
        else if (s.fn > 0) { p.frames = s.frames; p.alpha = s.alpha; p.fw = s.fw; p.fh = s.fh; p.fn = s.fn; p.vfps = s.vfps; p.still = s.still; p.gif = s.gif; p.texFrame = -1; PlaceNewPicture(d); }
        PushPad(d);
    }
    Toast(made ? "Chopped into " + std::to_string(made) + " pads" : "No clear hits in this clip");
    Dirty();
}
#if !defined(PLATFORM_WEB)
static std::string UrlEnc(const std::string& s) {
    std::string o; char b[4];
    for (unsigned char c : s) { if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c; else { snprintf(b, sizeof(b), "%%%02X", c); o += b; } }
    return o;
}
static std::string PathEnc(const std::string& s) { std::string o; size_t a = 0; while (true) { size_t k = s.find('/', a); o += UrlEnc(s.substr(a, k == std::string::npos ? std::string::npos : k - a)); if (k == std::string::npos) break; o += '/'; a = k + 1; } return o; }
static bool HttpText(const std::string& url, std::string& out) {
    static std::atomic<int> n{ 0 };
    std::string tmp = g_data + "net_" + std::to_string(++n) + ".tmp";
    bool ok = HttpGet(url, tmp, 8 << 20) && ReadAllFile(tmp, out);
    std::remove(tmp.c_str());
    return ok;
}
static bool HttpJson(const std::string& url, Json& j) { std::string t; if (!HttpText(url, t)) return false; bool ok = false; j = Json::parse(t, &ok); return ok; }
static double JNum(const Json& j, const char* k) { std::string t = j.str(k); return t.empty() ? j.num(k) : std::atof(t.c_str()); }
static double ParseLen(const std::string& t) {   // "123.4" or "01:02:03"
    double v = 0; size_t a = 0;
    while (true) { size_t k = t.find(':', a); v = v * 60 + std::atof(t.substr(a, k == std::string::npos ? std::string::npos : k - a).c_str()); if (k == std::string::npos) break; a = k + 1; }
    return v;
}
static void NetToast(const std::string& s) { std::lock_guard<std::mutex> l(g_phoneM); g_jToast = s; }
static std::mt19937 g_netRng((unsigned)time(nullptr));
static int NetRand(int n) { return n <= 1 ? 0 : (int)(g_netRng() % (unsigned)n); }
// RANDOM: a free film / ad / cartoon (or an old radio sound) from the Internet Archive, into a pad
static void RandomArchive() {
    if (g_netBusy.exchange(true)) { Toast("Still looking for the last random clip..."); return; }
    Toast("Looking for a random clip...");
    std::thread([] {
        struct Set { const char* mt; const char* q; double max; std::vector<std::string> ext; };
        static const Set sets[2] = {
            { "movies", "collection:(classic_tv_commercials OR prelinger OR animationandcartoons OR classic_cartoons OR feature_films OR ephemera)", 30e6, { ".mp4", ".m4v" } },
            { "audio", "collection:(oldtimeradio OR georgeblood OR netlabels)", 15e6, { ".mp3", ".ogg" } } };
        static int found[2] = { 0, 0 };
        bool done = false;
        for (int tries = 0; tries < 6 && !done; tries++) {
            int k = NetRand(10) < 7 ? 0 : 1;
            const Set& S = sets[k];
            std::string base = "https://archive.org/advancedsearch.php?q=" + UrlEnc(std::string("mediatype:") + S.mt + " AND " + S.q) + "&fl%5B%5D=identifier&output=json";
            Json j;
            if (!found[k]) { if (!HttpJson(base + "&rows=0", j)) continue; found[k] = j["response"].inum("numFound"); }
            int page = 1 + NetRand(std::max(1, std::min(found[k] / 50, 199)));
            if (!HttpJson(base + "&rows=50&page=" + std::to_string(page), j)) continue;
            const auto& docs = j["response"]["docs"].a;
            if (docs.empty()) continue;
            std::string id = docs[NetRand((int)docs.size())].str("identifier");
            if (id.empty() || !HttpJson("https://archive.org/metadata/" + UrlEnc(id), j)) continue;
            std::vector<const Json*> fs;
            for (auto& f : j["files"].a) {
                std::string nm = f.str("name"); double sz = JNum(f, "size");
                std::string low = nm; for (auto& c : low) c = (char)tolower((unsigned char)c);
                bool ext = false; for (auto& e : S.ext) ext |= low.size() > e.size() && low.compare(low.size() - e.size(), e.size(), e) == 0;
                if (ext && sz > 30e3 && sz < S.max) fs.push_back(&f);
            }
            if (fs.empty()) continue;
            const Json& f = *fs[NetRand((int)fs.size())];
            std::string nm = f.str("name"), ex = nm.substr(nm.rfind('.'));
            std::string safe; for (char c : id) safe += isalnum((unsigned char)c) || c == '-' || c == '_' ? c : '_';
            std::error_code ec; std::filesystem::create_directories(g_data + "media", ec);
            std::string local = g_data + "media/" + safe.substr(0, 60) + ex;
            NetToast("Downloading " + std::to_string((int)(JNum(f, "size") / 1e6 + 0.5)) + " MB from the Internet Archive...");
            if (!HttpGet("https://archive.org/download/" + UrlEnc(id) + "/" + PathEnc(nm), local, (int64_t)S.max + 1)) { std::remove(local.c_str()); continue; }
            double len = ParseLen(f.str("length"));
            if (len > 40) WriteAllFile(local + ".start", std::to_string(NetRand((int)(len - 30))));   // a piece of a long film
            std::string title = j["metadata"].str("title", id);
            { std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(local); }
            NetToast("Random: " + title.substr(0, 60));
            done = true;
        }
        if (!done) NetToast("No random clip this time (check the connection)");
        g_netBusy = false;
    }).detach();
}
// ---- YOUTUBE without a key: strange searches (Undertuber) on Piped mirrors, then Wikidata's YouTube ids
static std::mutex g_ytM;
static std::string g_ytId, g_ytTitle, g_ytMsg;
static std::string YtIdOf(std::string s) {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    while (!s.empty() && isspace((unsigned char)s.front())) s.erase(s.begin());
    auto ok = [](const std::string& t) { if (t.size() != 11) return false; for (char c : t) if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) return false; return true; };
    if (ok(s)) return s;
    for (const char* key : { "v=", "youtu.be/", "shorts/", "embed/", "live/" }) { size_t k = s.find(key); if (k != std::string::npos && ok(s.substr(k + strlen(key), 11))) return s.substr(k + strlen(key), 11); }
    return "";
}
static double g_ytStart = 0;   // the link's ?t= (seconds): the pad's piece starts there
static double YtStartOf(const std::string& s) {
    size_t k = std::string::npos;
    for (const char* key : { "?t=", "&t=", "?start=", "&start=" }) { k = s.find(key); if (k != std::string::npos) { k += strlen(key); break; } }
    if (k == std::string::npos) return 0;
    double t = 0, num = 0; bool any = false;
    for (; k < s.size(); k++) {
        char c = s[k];
        if (c >= '0' && c <= '9') { num = num * 10 + (c - '0'); any = true; }
        else if (c == 'h') { t += num * 3600; num = 0; } else if (c == 'm') { t += num * 60; num = 0; } else if (c == 's') { t += num; num = 0; }
        else break;
    }
    return any ? t + num : 0;
}
static std::string Utf8Of(int cp) { std::string o; if (cp < 0x80) o += (char)cp; else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 63)); } else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); } else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 63)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); } return o; }
static std::string VoidQuery() {
    static const char* cam[] = { "IMG_", "MVI_", "DSC_", "DSCN", "MOV0", "PIC_", "WP_", "VID_", "CIMG", "P10", "100_", "PICT", "SDV_", "MOV_", "DVC_", "CAM_", "GOPR", "GH01", "clip_", "video_", "rec_", "take_" };
    static const char* titles[] = { "untitled video", "my video", "test upload", "video (2)", "video (1)", "untitled project 1", "my movie", "new video", "first video", "untitled", "video0001", "home video", "birthday video", "vacation video", "upload", "vid0001", "new recording", "family video" };
    static const char* legacy[] = { ".rmvb", ".flv", "MiniDV", "Game Boy camera", "Amiga 500", "capture.avi", "DVCPRO", "webcam.wmv", "\"Sent from my BlackBerry\"", "\"Uploaded via Pixelpipe\"", "\"IP Camera\"", "\"Uploaded from my mobile phone\"" };
    static const char* logs[] = { "audio sync test", "render test", "webcam test", "do not watch", "test 00", "mic test" };
    static const int ranges[][2] = { { 0x0370, 0x05FF }, { 0x0600, 0x06FF }, { 0x0900, 0x097F }, { 0x10A0, 0x10FF }, { 0x16A0, 0x16FF }, { 0x1F300, 0x1F5FF }, { 0x1F600, 0x1F64F } };
    auto digits = [](int n) { std::string o; for (int i = 0; i < n; i++) o += (char)('0' + NetRand(10)); return o; };
    char b[64];
    switch (NetRand(9)) {
    case 0: { int y = 2005 + NetRand(21), m = 1 + NetRand(12), d = 1 + NetRand(28); snprintf(b, sizeof(b), NetRand(2) ? "%d%02d%02d" : "%d-%02d-%02d", y, m, d); return b; }
    case 1: snprintf(b, sizeof(b), "0x%08X", (unsigned)g_netRng()); return b;
    case 2: return legacy[NetRand(12)];
    case 3: return std::string(logs[NetRand(6)]) + " " + digits(2);
    case 4: case 5: return cam[NetRand(22)] + digits(4);
    case 6: { std::string o; int r = NetRand(7), n = 2 + NetRand(3); for (int i = 0; i < n; i++) o += Utf8Of(ranges[r][0] + NetRand(ranges[r][1] - ranges[r][0] + 1)); return o; }
    case 7: return titles[NetRand(18)];
    default: return NetRand(2) ? digits(4) : digits(3) + " " + digits(3);
    }
}
static void YtMsg(const std::string& m) { std::lock_guard<std::mutex> l(g_ytM); g_ytMsg = m; }
static void RandomYouTube() {
    if (g_netBusy.exchange(true)) { YtMsg("Still looking..."); return; }
    YtMsg("Looking for a video almost nobody has watched...");
    std::thread([] {
        static const char* mirrors[] = { "https://api.piped.private.coffee", "https://pipedapi.ducks.party", "https://pipedapi.leptons.xyz", "https://pipedapi.reallyaweso.me", "https://pipedapi.orangenet.cc" };
        static int good = 0;
        std::string id, title;
        for (int cast = 0; cast < 6 && id.empty(); cast++) {
            std::string q = VoidQuery();
            YtMsg("Casting: " + q + " ...");
            Json j; bool got = false;
            for (int m = 0; m < 5 && !got; m++) { int mi = (good + m) % 5; if (HttpJson(std::string(mirrors[mi]) + "/search?q=" + UrlEnc(q) + "&filter=videos", j)) { got = true; good = mi; } }
            if (!got) { if (cast >= 1) break; continue; }
            struct V { std::string id, t; double views; };
            std::vector<V> vs;
            for (auto& it : j["items"].a) {
                std::string u = it.str("url"); size_t k = u.find("v=");
                if (k == std::string::npos || it.num("duration") <= 0 || it.num("duration") > 1800 || it.boolean("isShort")) continue;
                std::string v = YtIdOf(u.substr(k + 2)); if (v.empty()) continue;
                vs.push_back({ v, it.str("title", "untitled"), it.num("views", -1) });
            }
            if (vs.empty()) continue;
            std::vector<V> rare; for (auto& v : vs) if (v.views >= 0 && v.views <= 1000) rare.push_back(v);
            if (!rare.empty()) { auto& v = rare[NetRand((int)rare.size())]; id = v.id; title = v.t; }
            else if (cast >= 4) { auto it = std::min_element(vs.begin(), vs.end(), [](const V& a, const V& b) { return (a.views < 0 ? 1e12 : a.views) < (b.views < 0 ? 1e12 : b.views); }); id = it->id; title = it->t; }
        }
        if (id.empty()) {   // Wikidata: a random one of the YouTube videos it knows (P1651)
            YtMsg("Asking Wikidata for a random YouTube video...");
            static int count = 0;
            auto ask = [](const std::string& q, Json& j) { return HttpJson("https://query.wikidata.org/sparql?format=json&query=" + UrlEnc(q), j); };
            Json j;
            if (!count) count = ask("SELECT (COUNT(*) AS ?n) WHERE { ?i wdt:P1651 ?v }", j) && !j["results"]["bindings"].a.empty() ? std::atoi(j["results"]["bindings"].a[0]["n"].str("value").c_str()) : 90000;
            for (int tries = 0; tries < 4 && id.empty(); tries++) {
                int off = NetRand(std::max(1, count - 40));
                if (!ask("SELECT ?v ?l WHERE { ?i wdt:P1651 ?v . OPTIONAL { ?i rdfs:label ?l FILTER(LANG(?l) = \"en\") } } OFFSET " + std::to_string(off) + " LIMIT 40", j)) continue;
                auto rows = j["results"]["bindings"].a;
                for (int k = 0; k < 6 && !rows.empty() && id.empty(); k++) {
                    size_t r = (size_t)NetRand((int)rows.size());
                    std::string v = YtIdOf(rows[r]["v"].str("value")), l = rows[r]["l"].str("value");
                    rows.erase(rows.begin() + r);
                    if (v.empty()) continue;
                    Json e;   // deleted / private videos are skipped (noembed answers an error)
                    if (HttpJson("https://noembed.com/embed?url=" + UrlEnc("https://www.youtube.com/watch?v=" + v), e) && !e.str("error").empty()) continue;
                    id = v; title = e.str("title", l);
                }
            }
        }
        { std::lock_guard<std::mutex> l(g_ytM); if (!id.empty()) { g_ytId = id; g_ytTitle = title; g_ytStart = 0; g_ytMsg = "Found: " + title; } else g_ytMsg = "No random video this time (check the connection)"; }
        g_netBusy = false;
    }).detach();
}
#if !defined(PLATFORM_ANDROID)
// the picture of one file + the sound of another (YouTube gives them apart) -> one MP4 of `secs` from `start`
static bool JoinPiece(const std::string& vid, const std::string& aud, double start, double secs, const std::string& out) {
    MediaInfo vi, ai;
    if (!MediaProbe(vid, vi) || !vi.hasV) return false;
    bool hasA = !aud.empty() && MediaProbe(aud, ai) && ai.hasA;
    double dur = std::max(vi.dur, hasA ? ai.dur : 0.0);
    if (start >= dur - 1) start = 0;
    secs = std::min(secs, dur - start);
    if (secs < 0.5) return false;
    std::vector<float> a;
    if (hasA) { WriteAllFile(aud + ".start", std::to_string(start)); MediaAudio(aud, secs, a); std::remove((aud + ".start").c_str()); }
    const int fps = 24;
    int ow = std::min(640, std::max(16, vi.w)) & ~1, oh = std::max(16, (int)std::lround((double)ow * vi.h / std::max(1, vi.w))) & ~1;
    VideoWriter* vw = WriterOpen(out, ow, oh, fps);
    if (!vw) return false;
    int64_t total = (int64_t)(secs * fps), done = 0;
    std::vector<uint8_t> rgba((size_t)ow * oh * 4, 255);
    for (double t = 0; t < secs && done < total; t += 2) {   // 2 s at a time (the memory stays small)
        std::vector<uint8_t> rgb; int w = 0, h = 0, n = 0;
        MediaFrames(vid, start + t, start + std::min(secs, t + 2), ow, fps, rgb, w, h, n);
        for (int k = 0; k < n && done < total; k++, done++) {
            if (w == ow && h == oh) for (size_t i = 0; i < (size_t)ow * oh; i++) { rgba[i * 4] = rgb[((size_t)k * ow * oh + i) * 3]; rgba[i * 4 + 1] = rgb[((size_t)k * ow * oh + i) * 3 + 1]; rgba[i * 4 + 2] = rgb[((size_t)k * ow * oh + i) * 3 + 2]; }
            WriterFrame(vw, rgba.data());
        }
        int64_t a0 = (int64_t)(t * 44100), a1 = std::min<int64_t>((int64_t)(a.size() / 2), (int64_t)(std::min(secs, t + 2) * 44100));
        if (a1 > a0) WriterAudio(vw, a.data() + a0 * 2, (int)(a1 - a0));
        else { std::vector<float> z((size_t)(std::min(secs, t + 2) * 44100 - t * 44100) * 2, 0.0f); if (!z.empty()) WriterAudio(vw, z.data(), (int)(z.size() / 2)); }
    }
    return WriterClose(vw) && done > 0;
}
static std::string YtDlpPath() { std::string p = plat::ExeDir() + "yt-dlp.exe"; return plat::Exists(p) ? p : std::string(); }
// DOWNLOAD: yt-dlp (next to Pocket) brings the MP4 with its picture and sound; the pad gets 30 s from the link's time
static void DownloadYouTube(const std::string& id, double start) {
    std::string exe = YtDlpPath();
    if (exe.empty()) { YtMsg("yt-dlp.exe is not next to PinguusPocket.exe"); return; }
    if (g_netBusy.exchange(true)) { YtMsg("Still busy..."); return; }
    YtMsg("Downloading with yt-dlp...");
    std::thread([exe, id, start] {
        std::error_code ec; std::filesystem::create_directories(g_data + "media", ec);
        std::string dir = g_data + "media/";
        for (auto& c : dir) if (c == '/') c = '\\';
        // the picture (H.264 MP4, 480 lines at most) and the sound (M4A) apart: YouTube rarely gives them together now
        std::string cmd = "\"" + exe + "\" -f \"bv*[ext=mp4][vcodec^=avc1][height<=480]/bv*[ext=mp4][height<=480]/bv*[height<=480],ba[ext=m4a]/ba\" --no-playlist --no-part --newline --no-mtime"
                          " --max-filesize 300M --print after_move:filepath -o \"" + dir + "yt_" + id + "_%(format_id)s.%(ext)s\" \"https://www.youtube.com/watch?v=" + id + "\"";
        std::vector<std::string> files; std::string err;
        int code = PcRun(cmd, [&](const std::string& ln) {
            if (ln.rfind("[download]", 0) == 0) { size_t pc = ln.find('%'); if (pc != std::string::npos) { size_t a = ln.find_last_of(' ', pc); YtMsg("Downloading " + ln.substr(a + 1, pc - a) + " (" + std::to_string(files.size() + 1) + " of 2)..."); } }
            else if (ln.rfind("ERROR", 0) == 0) err = ln.substr(0, 160);
            else if (ln.size() > 4 && plat::Exists(ln)) files.push_back(ln);
        });
        std::string vid, aud;
        for (auto& f : files) { MediaInfo mi; if (MediaProbe(f, mi)) { if (mi.hasV && vid.empty()) vid = f; else if (mi.hasA && aud.empty()) aud = f; } }
        std::string path;
        if (code == 0 && !vid.empty()) {
            YtMsg("Joining picture + sound (30 s)...");
            std::string out = dir + "yt_" + id + "_" + std::to_string((int)start) + ".mp4";
            if (JoinPiece(vid, aud, start, 30, out)) path = out;
            else err = "could not join the picture and the sound";
        } else if (code == 0 && !aud.empty()) path = aud;   // sound only
        for (auto& f : files) if (f != path) std::remove(f.c_str());
        if (!path.empty()) {
            { std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(path); }
            YtMsg("In a pad: 30 s from " + std::to_string((int)start / 60) + ":" + (((int)start % 60) < 10 ? "0" : "") + std::to_string((int)start % 60));
            NetToast("YouTube: into a pad");
        } else YtMsg(err.empty() ? "yt-dlp could not download it (code " + std::to_string(code) + ")" : err);
        g_netBusy = false;
    }).detach();
}
#endif
static void DrawYouTube() {
    DrawRectangle(0, 0, (int)LW, (int)LH, Color{ 0, 0, 0, 190 });
    float w = std::min(LW - 40, 900.0f), h = std::min(LH - 40, 560.0f);
    Rectangle r = { (LW - w) / 2, (LH - h) / 2, w, h };
    ui::Box(r, ui::PANEL); ui::BoxLine(r, ui::ROSE, 0, 2);
    ui::Text(r.x + 20, r.y + 18, "YOUTUBE: GRAB A PIECE", 30, ui::TEXT);
    std::string id, title, msg;
    { std::lock_guard<std::mutex> l(g_ytM); id = g_ytId; title = g_ytTitle; msg = g_ytMsg; }
    Rectangle tf = { r.x + 20, r.y + 76, w - 40, 64 };
    ui::Box(tf, ui::BG); ui::BoxLine(tf, ui::ACCENT, 0, 2);
    ui::Text(tf.x + 14, tf.y + 8, id.empty() ? "no video yet: paste a link or RANDOM" : "youtube.com/watch?v=" + id, 20, id.empty() ? ui::DIM : ui::TEXT);
    ui::Text(tf.x + 14, tf.y + 34, ui::Ellipsis(title, tf.width - 28), 20, ui::DIM);
    float bw = (w - 40 - 12) / 2, y = tf.y + tf.height + 16;
    if (IconButton({ r.x + 20, y, bw, 70 }, IC_COPY, false, ui::ACCENT, "PASTE LINK")) AskClipboard();
    if (IconButton({ r.x + 32 + bw, y, bw, 70 }, IC_STAR, g_netBusy, ui::ACCENT2, g_netBusy ? "LOOKING..." : "RANDOM", !g_netBusy)) RandomYouTube();
    y += 86;
#if defined(PLATFORM_ANDROID)
    if (IconButton({ r.x + 20, y, w - 40, 90 }, IC_PLAY, true, ui::ROSE, "OPEN + GRAB", !id.empty())) {
        g_ytOn = false; g_pickFor = -1;
        GrabYouTube("https://www.youtube.com/watch?v=" + id);
    }
#else
    bool have = !YtDlpPath().empty();
    float gw = 230;
    if (IconButton({ r.x + 20, y, w - 52 - gw, 90 }, IC_IMPORT, true, ui::ROSE, g_netBusy ? "DOWNLOADING..." : "DOWNLOAD INTO A PAD", !id.empty() && have && !g_netBusy)) { g_pickFor = -1; double st; { std::lock_guard<std::mutex> l(g_ytM); st = g_ytStart; } DownloadYouTube(id, st); }
    if (IconButton({ r.x + w - 20 - gw, y, gw, 90 }, IC_FULL, false, ui::ACCENT, "OR GRAB IT", !id.empty())) { g_ytOn = false; g_pickFor = -1; GrabYouTube("https://www.youtube.com/watch?v=" + id); }
#endif
    y += 106;
    ui::Text(r.x + 20, y, ui::Ellipsis(msg, w - 40), 20, ui::VALUE);
#if defined(PLATFORM_ANDROID)
    ui::Text(r.x + 20, y + 32, "Allow the screen grab; the video opens in Pocket: play it, STOP.", 20, ui::DIM);
    ui::Text(r.x + 20, y + 58, "Or SHARE a link from the YouTube app to Pinguus Pocket.", 20, ui::DIM);
#else
    if (YtDlpPath().empty()) ui::Text(r.x + 20, y + 32, "DOWNLOAD needs yt-dlp.exe next to PinguusPocket.exe (github.com/yt-dlp).", 20, ui::DANGER);
    else ui::Text(r.x + 20, y + 32, "The video (picture + sound) into a pad: 30 s from the link's ?t= time.", 20, ui::DIM);
    ui::Text(r.x + 20, y + 58, "Use videos you may use. GRAB: the browser window instead.", 20, ui::DIM);
#endif
    if (IconButton({ r.x + w - 170, r.y + 12, 150, 56 }, IC_CLOSE, false, ui::ACCENT, "CLOSE")) g_ytOn = false;
    if (!g_eaten) for (auto& t : g_tp) if (!WasDown(t.id) && !CheckCollisionPointRec(t.p, r)) { g_ytOn = false; g_eaten = true; }
    g_eaten = true;
}
#endif
// COPY PAD -> PASTE: the same clip, cut, sound and look (then each one changes on its own)
static void PastePad(int src, int d) {
    if (src < 0 || d < 0 || src == d || !g_pad[src].used) return;
    Pad s = g_pad[src]; s.tex = Texture2D{}; s.scrubTex = Texture2D{};
    ClearPad(d);
    Pad& p = g_pad[d];
    p.used = true; p.path = s.path; p.name = s.name; p.mi = s.mi; p.full = s.full; p.in = s.in; p.out = s.out;
    p.root = s.root; p.cents = s.cents; p.tune = s.tune; p.inTune = s.inTune; p.look = s.look; p.snd = s.snd; p.snd.mute = p.snd.solo = false;
    p.pic = s.pic; p.frames = s.frames; p.alpha = s.alpha; p.fw = s.fw; p.fh = s.fh; p.fn = s.fn; p.vfps = s.vfps; p.still = s.still; p.gif = s.gif; p.texFrame = -1;
    if (s.loading) { g_saved[d] = { true, s.in, s.out, s.tune, s.inTune }; StartLoad(d, s.path); if (!s.pic.empty()) StartPicture(d, s.pic); }
    else if (p.fn > 0) PlaceNewPicture(d);
    PushPad(d);
    Toast("Pasted into " + std::string(1, (char)('A' + d / GPADS)) + kKoLabel[d % GPADS]);
    Dirty();
}
// one clip into the 12 pads of a group: at its hits (12 or more), or 12 equal parts; then to the KO II's pads of that group
static void ChopToGroup(int src, int g, bool toKo) {
    Pad s = g_pad[src]; s.tex = Texture2D{}; s.scrubTex = Texture2D{};   // a copy: the clip may be in that group
    if (!s.full) { Toast("CHOP needs a clip with sound"); return; }
    double total = s.full->frames / (double)PSR;
    if (total < 0.24) { Toast("Too short to cut into 12"); return; }
    std::vector<double> t;
#if !defined(PLATFORM_WEB)
    { std::vector<MidiNote> notes = DetectOnsets(*s.full, 0, 0.6f, 0.09); for (auto& n : notes) t.push_back(n.t); }
#endif
    bool hits = t.size() >= GPADS;
    if (!hits) { t.clear(); for (int k = 0; k < GPADS; k++) t.push_back(total * k / GPADS); }
    for (int k = 0; k < GPADS; k++) {
        double a = t[k], b = k + 1 < (int)t.size() ? t[k + 1] : total;
        if (hits) b = std::min(b, a + 1.5);
        int d = g * GPADS + k;
        ClearPad(d);
        Pad& p = g_pad[d];
        p.used = true; p.path = s.path; p.name = s.name + " " + std::to_string(k + 1);
        p.mi = s.mi; p.full = s.full; p.in = a; p.out = std::max(a + 0.02, b);
        p.root = s.root; p.cents = s.cents;
        p.tune = 0; p.inTune = false; p.look = s.look; p.snd = s.snd; p.snd.mute = p.snd.solo = false;
        if (!s.pic.empty()) { p.placeBox = true; StartPicture(d, s.pic); }
        else if (s.mi.hasV && !IsPicture(s.path)) { p.placeBox = true; ReloadFrames(d); }
        else if (s.fn > 0) { p.frames = s.frames; p.alpha = s.alpha; p.fw = s.fw; p.fh = s.fh; p.fn = s.fn; p.vfps = s.vfps; p.still = s.still; p.gif = s.gif; p.texFrame = -1; PlaceNewPicture(d); }
        PushPad(d);
    }
    SetGroup(g, true);
    Toast(std::string("Chopped into group ") + (char)('A' + g) + (hits ? " (at its hits)" : " (12 equal parts)") + (toKo ? ": sending to the KO II..." : ""), 4);
    Dirty();
    if (toKo) { std::vector<int> v; for (int k = 0; k < GPADS; k++) v.push_back(g * GPADS + k); Ko2SendPads(v, true); }
}
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
static void DrawGrabPick() {
    DrawRectangle(0, 0, (int)LW, (int)LH, Color{ 0, 0, 0, 190 });
    float w = std::min(LW - 40, 900.0f), h = std::min(LH - 40, 640.0f);
    Rectangle r = { (LW - w) / 2, (LH - h) / 2, w, h };
    ui::Box(r, ui::PANEL); ui::BoxLine(r, ui::ROSE, 0, 2);
    ui::Text(r.x + 20, r.y + 18, "GRAB WHICH WINDOW?", 30, ui::TEXT);
    ui::Text(r.x + 20, r.y + 60, "Its picture + the sound of the PC, 30 s at most. Play it, then STOP here.", 20, ui::DIM);
    float y = r.y + 100;
    for (size_t i = 0; i < g_grabWins.size() && y + 56 < r.y + h - 10; i++) {
        if (IconButton({ r.x + 20, y, w - 40, 52 }, IC_FULL, false, ui::ROSE, ui::Ellipsis(g_grabWins[i].title, w - 120).c_str())) {
            plat::MakeDirs(g_data + "media");
            time_t t = time(nullptr); char nb[64]; strftime(nb, sizeof(nb), "%Y%m%d_%H%M%S_grab.mp4", localtime(&t));
            if (PcGrabStart(g_grabWins[i].hwnd, g_data + "media/" + nb)) { g_grabState = 1; Toast("GRABBING: go to that window and play it; STOP here when you have it", 5); }
            g_grabPick = false;
        }
        y += 58;
    }
    if (g_grabWins.empty()) ui::Text(r.x + 20, y, "No windows to grab", 20, ui::TEXT);
    if (IconButton({ r.x + w - 170, r.y + 12, 150, 56 }, IC_CLOSE, false, ui::ACCENT, "CLOSE")) g_grabPick = false;
    g_eaten = true;
}
#endif
struct PendNote { double t; int pad; float vel; bool on; };
static std::vector<PendNote> g_notePend;   // notes for the KO II, waiting for their moment
static void PhoneStep() {
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
    if (g_ytFindUntil > 0 && g_grabState == 0) {   // OPEN + GRAB: the browser window with the video
        static double next = 0;
        if (GetTime() > g_ytFindUntil) { g_ytFindUntil = 0; Toast("Could not find the YouTube window: use GRAB ANOTHER APP", 6); }
        else if (GetTime() > next) {
            next = GetTime() + 0.5;
            for (auto& wdw : PcListWindows()) if (wdw.title.find("YouTube") != std::string::npos && wdw.title.find("Pinguus") == std::string::npos) {
                plat::MakeDirs(g_data + "media");
                time_t t = time(nullptr); char nb[64]; strftime(nb, sizeof(nb), "%Y%m%d_%H%M%S_youtube.mp4", localtime(&t));
                if (PcGrabStart(wdw.hwnd, g_data + "media/" + nb)) { g_grabState = 1; Toast("GRABBING YouTube: play it, then come back and STOP (30 s at most)", 6); }
                g_ytFindUntil = 0;
                break;
            }
        }
    }
    if (g_micState == 1 && PcMicState() >= 2) {   // the recording is written: into a pad
        bool ok = PcMicState() == 2;
        std::string res = PcMicTake();
        g_micState = 0;
        if (ok) { std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(res); } else Toast("Recording: " + res, 5);
    }
    if (g_grabState == 1 && PcGrabState() >= 2) {   // the grab is written: into a pad
        bool ok = PcGrabState() == 2;
        std::string res = PcGrabTake();
        g_grabState = 0;
        if (ok) { std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(res); Toast("Grabbed: into a pad"); }
        else Toast("Grab: " + res);
    }
    if (IsFileDropped()) {   // files dragged onto the window: into pads
        FilePathList fl = LoadDroppedFiles();
        { std::lock_guard<std::mutex> l(g_pickM); for (unsigned i = 0; i < fl.count; i++) g_picked.push_back(fl.paths[i]); }
        UnloadDroppedFiles(fl);
    }
#endif
    std::vector<MidiEvt> q;
    std::vector<ClockEvt> cq;
    MidiIoPoll();
    {
        std::lock_guard<std::mutex> l(g_phoneM);
        q.swap(g_midiQ);
        cq.swap(g_clockQ);
        if (!g_jToast.empty()) { Toast(g_jToast, 4); g_jToast.clear(); }
        if (g_midiNameNew) { g_midiNameNew = false; if (!g_midiName.empty()) Toast("MIDI: " + g_midiName + " plays the pads"); }
    }
#if !defined(PLATFORM_WEB)
    {   // PASTE LINK: the clipboard came
        std::string c; bool got = false;
        { std::lock_guard<std::mutex> l(g_phoneM); if (g_clipNew) { g_clipNew = false; c = g_clip; got = true; } }
#if defined(PLATFORM_ANDROID)
        { std::lock_guard<std::mutex> l(g_phoneM); if (g_ytShareOpen) { g_ytShareOpen = false; g_ytOn = true; g_importMenu = false; } }
#endif
        if (got) { std::string id = YtIdOf(c); std::lock_guard<std::mutex> l(g_ytM); if (!id.empty()) { g_ytId = id; g_ytTitle = ""; g_ytStart = YtStartOf(c); char b[80]; snprintf(b, sizeof(b), g_ytStart > 0 ? "Link pasted: the pad starts at %d:%02d" : "Link pasted", (int)g_ytStart / 60, (int)g_ytStart % 60); g_ytMsg = b; } else g_ytMsg = "No YouTube link in the clipboard: copy one first"; }
    }
#endif
    for (auto& e : q) {   // notes 36-51 (drum pads) = pads 1-16, any other note: note mod 16
        if (e.note < 0 || e.note > 127) continue;
        if (e.on && g_learn && g_learnPad >= 0) {   // LEARN: this note now plays that pad
            for (int n = 0; n < 128; n++) if (g_noteMap[n] == g_learnPad) g_noteMap[n] = -1;
            g_noteMap[e.note] = g_learnPad;
            Toast("Note " + std::to_string(e.note) + " plays pad " + std::to_string(g_learnPad + 1) + " now");
            g_learnPad = -1; Dirty();
        }
        int pad = g_noteMap[e.note];
        if (pad == -2) pad = g_group * GPADS + e.note % GPADS;   // a plain keyboard: the group on screen
        if (pad < 0) continue;
        if (e.on && g_koFollow && g_noteMap[e.note] != -2 && pad / GPADS != g_group) SetGroup(pad / GPADS, false);   // a pad of another KO II group: show it
        if (e.on) TriggerPad(pad, true, std::max(0.15f, e.vel / 127.0f), true);
        else TriggerPad(pad, false, 0, true);
    }
    {   // KO II sound: Pocket is silent and sends each hit to the KO II as its pad's note, on time
        std::vector<Engine::NoteOut> no; int64_t clk;
        { std::lock_guard<std::mutex> l(g_eng.m); g_eng.silent = g_koSound; g_eng.wantNotes = g_koSound && Ko2Present(); no.swap(g_eng.noteOut); clk = g_eng.clock; }
        double now = HostTime();
        for (auto& e : no) g_notePend.push_back({ now + (e.at - clk) / (double)PSR, e.pad, e.vel, e.on });
        std::stable_sort(g_notePend.begin(), g_notePend.end(), [](const PendNote& a, const PendNote& b) { return a.t < b.t; });
        size_t k = 0;
        for (; k < g_notePend.size() && g_notePend[k].t <= now + 0.004; k++) {
            uint8_t m[3] = { (uint8_t)(g_notePend[k].on ? 0x90 : 0x80), (uint8_t)KoNote(g_notePend[k].pad), (uint8_t)(g_notePend[k].on ? std::clamp((int)std::lround(g_notePend[k].vel * 127), 1, 127) : 0) };
            MidiSend(m, 3);
        }
        g_notePend.erase(g_notePend.begin(), g_notePend.begin() + k);
        if (!g_koSound) g_notePend.clear();
    }
    if (g_clockMode == 1) ClockFollow(cq);
    ClockLead(g_clockMode == 2);
#if defined(PLATFORM_WEB)
    { bool pl; double bpm, beat; { std::lock_guard<std::mutex> l(g_eng.m); pl = g_eng.playing; bpm = g_eng.bpm; beat = (double)(g_eng.pass * g_eng.loopLen() + g_eng.pos) / std::max<int64_t>(1, g_eng.beatLen()); }
      js_clock_state(g_clockMode, pl, bpm, beat); }
#endif
    Ko2Step();
    // motion: tilt to the side = the whole mix through a filter, shake = the last 1/16 repeats
    SensorsEnable(g_phone.tilt || g_phone.shake);
    float side = g_portrait ? g_acc[0] : g_acc[1];
    float lp = 20000;
    if (g_phone.tilt) { float k = std::clamp((std::fabs(side) / 9.81f - 0.15f) / 0.6f, 0.0f, 1.0f); lp = 20000.0f * std::pow(0.012f, k); }
    float mag = std::sqrt(g_acc[0] * g_acc[0] + g_acc[1] * g_acc[1] + g_acc[2] * g_acc[2]);
    if (g_phone.shake && std::fabs(mag - 9.81f) > 7) g_shakeUntil = GetTime() + 0.3;
    { std::lock_guard<std::mutex> l(g_eng.m); g_eng.masterLp = lp; g_eng.repeatOn = g_phone.shake && GetTime() < g_shakeUntil; }
    // the live camera's picture
    if (g_camPad >= 0 && g_pad[g_camPad].cam) {
        std::lock_guard<std::mutex> l(g_camM);
        if (g_camSeq != g_camSeen && g_camW > 0) {
            g_camSeen = g_camSeq;
            Pad& p = g_pad[g_camPad];
            p.frames = g_camRGB; p.alpha.clear(); p.fw = g_camW; p.fh = g_camH; p.fn = 1; p.still = true; p.gif = false; p.texFrame = -1;
            if (p.placeBox) { p.placeBox = false; PlaceNewPicture(g_camPad); }
        }
    }
}
static int g_menuTab = 0;   // 0 PHONE, 1 KO II MIDI, 2 KO II SAMPLES, 3 PROJECT
static int g_projPage = 0;
static double g_delArm = 0;
static void DrawNameEntry() {   // SAVE AS: a name with the screen keys (or the PC keyboard)
    DrawRectangle(0, 0, (int)LW, (int)LH, Color{ 0, 0, 0, 200 });
    float w = std::min(LW - 24, 900.0f), h = std::min(LH - 24, 600.0f);
    Rectangle r = { (LW - w) / 2, (LH - h) / 2, w, h };
    ui::Box(r, ui::PANEL); ui::BoxLine(r, ui::VALUE, 0, 2);
    ui::Text(r.x + 20, r.y + 16, "SAVE AS: A NAME", 30, ui::TEXT);
    Rectangle tf = { r.x + 20, r.y + 60, w - 40, 64 };
    ui::Box(tf, ui::BG); ui::BoxLine(tf, ui::ACCENT, 0, 2);
    bool blink = std::fmod(GetTime(), 1.0) < 0.6;
    ui::Text(tf.x + 14, tf.y + 16, g_nameText + (blink ? "_" : " "), 30, ui::TEXT);
    for (int c = GetCharPressed(); c > 0; c = GetCharPressed()) if (g_nameText.size() < 24 && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_')) g_nameText += (char)c;
    bool ok = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER);
    if (IsKeyPressed(KEY_BACKSPACE) && !g_nameText.empty()) g_nameText.pop_back();
    bool cancel = IsKeyPressed(KEY_ESCAPE);
    static const char* rows[4] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM_" };
    float ky = tf.y + tf.height + 16, kh = std::min(64.0f, (r.y + h - 100 - ky) / 4 - 8);
    for (int rr = 0; rr < 4; rr++) {
        int n = (int)strlen(rows[rr]);
        float kw = (w - 40 - 9 * 8) / 10;
        for (int k = 0; k < n; k++) {
            Rectangle kb = { r.x + 20 + k * (kw + 8), ky + rr * (kh + 8), kw, kh };
            char lab[2] = { rows[rr][k], 0 };
            if (IconButton(kb, -1, false, ui::ACCENT, lab) && g_nameText.size() < 24) g_nameText += lab[0];
        }
    }
    float by = r.y + h - 84, bw = (w - 40 - 36) / 4;
    if (IconButton({ r.x + 20, by, bw, 64 }, -1, false, ui::ACCENT, "SPACE") && g_nameText.size() < 24) g_nameText += ' ';
    if (IconButton({ r.x + 32 + bw, by, bw, 64 }, IC_UNDO, false, ui::ACCENT, "DELETE") && !g_nameText.empty()) g_nameText.pop_back();
    if (IconButton({ r.x + 44 + bw * 2, by, bw, 64 }, IC_CLOSE, false, ui::DANGER, "CANCEL")) cancel = true;
    if (IconButton({ r.x + 56 + bw * 3, by, bw, 64 }, IC_SAVE, true, ui::VALUE, "SAVE")) ok = true;
    if (ok) { g_nameOn = false; SaveProjectAs(g_nameText); }
    else if (cancel) g_nameOn = false;
    g_eaten = true;
}
static void DrawPhoneMenu() {
    DrawRectangle(0, 0, (int)LW, (int)LH, Color{ 0, 0, 0, 170 });
    float w = std::min(LW - 40, 900.0f), h = std::min(LH - 40, 680.0f);
    Rectangle r = { (LW - w) / 2, (LH - h) / 2, w, h };
    ui::Box(r, ui::PANEL); ui::BoxLine(r, ui::VALUE, 0, 2);
    {   // the tabs (the web has no PHONE tab)
#if defined(PLATFORM_WEB)
        if (g_menuTab == 0) g_menuTab = 1;
        const int first = 1;
#else
        const int first = 0;
#endif
        static const char* tn[4] = { "PHONE", "KO II MIDI", "KO II SAMPLES", "PROJECT" };
        int n = 4 - first;
        float tw = (w - 40 - 160 - 10 * (n - 1)) / n;
        for (int t = first; t < 4; t++) {
            Rectangle tr = { r.x + 20 + (t - first) * (tw + 10), r.y + 12, tw, 56 };
            if (IconButton(tr, -1, g_menuTab == t, ui::VALUE, tn[t])) { g_menuTab = t; if (t == 1 || t == 2) MidiIoStart(); }
        }
    }
    float bw = (w - 40 - 12) / 2, y = r.y + 84, bh = 80;
    if (g_menuTab == 0) {
        if (IconButton({ r.x + 20, y, bw, bh }, IC_BEAT, g_phone.force, ui::ACCENT2, "TOUCH FORCE = VOLUME")) { g_phone.force = !g_phone.force; Dirty(); }
        if (IconButton({ r.x + 32 + bw, y, bw, bh }, IC_SPEAKER, g_phone.vibrate, ui::ACCENT2, "VIBRATE ON HITS")) { g_phone.vibrate = !g_phone.vibrate; if (g_phone.vibrate) Vibrate(30); Dirty(); }
        y += bh + 12;
        if (IconButton({ r.x + 20, y, bw, bh }, IC_WAVE, g_phone.tilt, ui::ACCENT, "TILT = FILTER")) { g_phone.tilt = !g_phone.tilt; Dirty(); }
        if (IconButton({ r.x + 32 + bw, y, bw, bh }, IC_LOOP, g_phone.shake, ui::ACCENT, "SHAKE = REPEAT")) { g_phone.shake = !g_phone.shake; Dirty(); }
        y += bh + 14;
        ui::Text(r.x + 20, y, "Tilt: the mix gets darker. Shake: the last 1/16 repeats.", 20, ui::DIM);
        y += 40;
        if (IconButton({ r.x + 20, y, w - 40, bh }, IC_MIDI, false, ui::ACCENT, "FIND BLUETOOTH MIDI")) FindBtMidi();
    } else if (g_menuTab == 1) {
        std::string mn = MidiOutName();
        bool ko = Ko2Present();
        ui::Text(r.x + 20, y, ko ? "EP-133 K.O. II connected" : mn.empty() ? "No MIDI device: plug the KO II (USB)" : "MIDI: " + mn, 20, ko ? ui::VALUE : ui::TEXT);
#if defined(PLATFORM_WEB)
        if (IconButton({ r.x + w - 260, y - 8, 240, 40 }, IC_MIDI, false, ui::ACCENT, "ALLOW MIDI")) MidiIoStart();
#endif
        y += 40;
        ui::Text(r.x + 20, y, "TEMPO + START / STOP", 20, ui::ACCENT); y += 28;
        float tw = (w - 40 - 24) / 3;
        const char* cm[3] = { "OFF", "FOLLOW THE KO II", "POCKET LEADS" };
        for (int i = 0; i < 3; i++) if (IconButton({ r.x + 20 + i * (tw + 12), y, tw, 64 }, -1, g_clockMode == i, ui::ROSE, cm[i])) { g_clockMode = i; Dirty(); }
        y += 72;
        ui::Text(r.x + 20, y, g_clockMode == 1 ? "On the KO II: clock in (SYSTEM 101). Its PLAY starts Pocket." : g_clockMode == 2 ? "On the KO II: clock in (SYSTEM 101). Pocket's PLAY starts it." : "Each one keeps its own tempo.", 20, ui::DIM);
        y += 40;
        ui::Text(r.x + 20, y, "PADS", 20, ui::ACCENT); y += 28;
        if (IconButton({ r.x + 20, y, bw, 64 }, IC_HAND, g_learn, ui::VALUE, g_learn ? "LEARN ON: TAP A PAD" : "LEARN")) { g_learn = !g_learn; g_learnPad = -1; if (g_learn) { g_phoneMenu = false; Toast("LEARN: tap a Pocket pad, then hit a KO II pad", 5); } }
        if (IconButton({ r.x + 32 + bw, y, bw, 64 }, IC_UNDO, false, ui::ACCENT, "BACK TO NORMAL")) { DefaultNoteMap(); Toast("Each KO II pad plays the same Pocket pad (A-D)"); Dirty(); }
        y += 72;
        ui::Text(r.x + 20, y, "Normal: every KO II pad plays the same Pocket pad (groups A-D).", 20, ui::DIM);
        y += 40;
        ui::Text(r.x + 20, y, "GROUPS A-D", 20, ui::ACCENT); y += 28;
        if (IconButton({ r.x + 20, y, bw, 64 }, IC_ARROW, g_koFollow, ui::VALUE, "FOLLOW THE KO II'S GROUP")) { g_koFollow = !g_koFollow; Dirty(); }
        if (IconButton({ r.x + 32 + bw, y, bw, 64 }, IC_MIDI, g_koLeadGroup, ui::VALUE, "A-D ALSO CHANGES THE KO II")) {
            g_koLeadGroup = !g_koLeadGroup; Dirty();
            if (g_koLeadGroup && ko) { Ko2SetGroup(g_group); Toast(std::string("The KO II shows group ") + (char)('A' + g_group) + " now", 3); }
        }
        y += 72;
        ui::Text(r.x + 20, y, ui::Ellipsis("Follow: hit a KO II pad of C, Pocket shows C. A-D: Pocket picks the KO II group.", w - 40), 20, ui::DIM);
    } else if (g_menuTab == 2) {
        std::string mn = MidiOutName();
        bool ko = Ko2Present();
        ui::Text(r.x + 20, y, ko ? "EP-133 K.O. II connected: its OPEN PROJECT" : mn.empty() ? "No MIDI device: plug the KO II (USB)" : "MIDI: " + mn + " (not a KO II)", 20, ko ? ui::VALUE : ui::TEXT);
#if defined(PLATFORM_WEB)
        if (IconButton({ r.x + w - 260, y - 8, 240, 40 }, IC_MIDI, false, ui::ACCENT, "ALLOW MIDI")) MidiIoStart();
#endif
        y += 40;
        std::string gl(1, (char)('A' + g_group));
        int n = 0, ng = 0; for (int i = 0; i < NPAD; i++) { bool s = g_pad[i].used && g_pad[i].full; n += s; ng += s && i / GPADS == g_group; }
        ui::Text(r.x + 20, y, "POCKET -> KO II: FREE SLOTS + THE SAME PAD", 20, ui::ACCENT);
        if (IconButton({ r.x + w - 290, y - 8, 270, 38 }, IC_WAND, g_koWithFx, ui::ROSE, g_koWithFx ? "WITH AUDIO FX" : "RAW (NO FX)", !g_ko.step)) {
            g_koWithFx = !g_koWithFx; Dirty();
            Toast(g_koWithFx ? "Sent WITH each pad's audio FX (tune, filters, crush, glitch, echo, room), tails included" : "Sent RAW: the cut and its volume only", 5);
        }
        y += 34;
        if (g_ko.step) {
            Rectangle pr = { r.x + 20, y, w - 40, 64 };
            ui::Box(pr, ui::BG);
            ui::Box({ pr.x, pr.y, pr.width * std::clamp(Ko2Progress(), 0.0f, 1.0f), pr.height }, ui::ACCENT);
            ui::TextCenter(pr, ui::Ellipsis(g_ko.msg, pr.width - 20), 20, ui::TEXT);
            y += 72;
        } else {
            float tw = (w - 40 - 24) / 3;
            bool armA = Ko2Armed(-1), armG = Ko2Armed(-10 - g_group);
            if (IconButton({ r.x + 20, y, tw, 64 }, IC_EXPORT, armA, ui::DANGER, armA ? "TAP AGAIN: ALL" : ("SEND ALL " + std::to_string(n)).c_str(), ko && n > 0)) {
                if (armA) { std::vector<int> all; for (int i = 0; i < NPAD; i++) all.push_back(i); Ko2SendPads(all, true); } else Ko2Arm(-1);
            }
            if (IconButton({ r.x + 32 + tw, y, tw, 64 }, IC_EXPORT, armG, ui::DANGER, armG ? ("TAP AGAIN: GROUP " + gl).c_str() : ("SEND GROUP " + gl + " (" + std::to_string(ng) + ")").c_str(), ko && ng > 0)) {
                if (armG) { std::vector<int> v; for (int k = 0; k < GPADS; k++) v.push_back(g_group * GPADS + k); Ko2SendPads(v, true); } else Ko2Arm(-10 - g_group);
            }
            if (IconButton({ r.x + 44 + tw * 2, y, tw, 64 }, IC_UNDO, false, ui::ACCENT, "UNDO ON KO II", ko && Ko2HasUndo())) Ko2Undo();
            y += 72;
            ui::Text(r.x + 20, y, "KO II -> POCKET", 20, ui::ACCENT); y += 28;
            bool armB = Ko2Armed(-20 - g_group);
            if (IconButton({ r.x + 20, y, bw, 64 }, IC_IMPORT, armB, ui::DANGER, armB ? ("TAP AGAIN: REPLACES POCKET'S " + gl).c_str() : ("BRING KO II GROUP " + gl).c_str(), ko)) {
                if (armB) Ko2Read(g_group * GPADS, g_group * GPADS + GPADS, true); else Ko2Arm(-20 - g_group);
            }
            if (IconButton({ r.x + 32 + bw, y, bw, 64 }, IC_EYE, false, ui::ACCENT, "SHOW KO II PAD NAMES", ko)) Ko2Read(0, NPAD, false);
            y += 72;
            if (IconButton({ r.x + 20, y, w - 40, 64 }, IC_MIC, false, ui::ROSE, ("RECORD THE KO II'S SOUND INTO GROUP " + gl).c_str(), ko)) { g_phoneMenu = false; g_pickFor = -1; StartKoMic(); }
        }
        y += 72;
        ui::Text(r.x + 20, y, ui::Ellipsis(!g_ko.msg.empty() && !g_ko.step ? g_ko.msg : "Pocket pad B7 -> KO II pad B7. UNDO puts the KO II pads back and deletes Pocket's sounds.", w - 40), 20, ui::DIM);
        y += 30;
        ui::Text(r.x + 20, y, ui::Ellipsis("CHOP 12 INTO A GROUP: in a pad's editor. RECORD: play the KO II, then STOP.", w - 40), 20, ui::DIM);
    } else {   // PROJECT
        ui::Text(r.x + 20, y, "OPEN NOW: " + g_projName, 30, ui::TEXT);
        y += 50;
        float tw = (w - 40 - 12) / 2;
        if (IconButton({ r.x + 20, y, tw, 64 }, IC_PLUS, false, ui::ACCENT, "NEW (EMPTY)")) NewProject();
        if (IconButton({ r.x + 32 + tw, y, tw, 64 }, IC_SAVE, false, ui::VALUE, "SAVE AS...")) { g_nameText = g_projName; g_nameOn = true; }
        y += 80;
        auto list = ListProjects();
        if (std::find(list.begin(), list.end(), g_projName) == list.end()) list.push_back(g_projName);
        ui::Text(r.x + 20, y, "OPEN (" + std::to_string(list.size()) + ")", 20, ui::ACCENT);
        int per = 6, pages = ((int)list.size() + per - 1) / per;
        g_projPage = std::clamp(g_projPage, 0, std::max(0, pages - 1));
        if (pages > 1) {
            if (IconButton({ r.x + w - 260, y - 10, 110, 40 }, IC_MINUS, false, ui::ACCENT, "BACK", g_projPage > 0)) g_projPage--;
            if (IconButton({ r.x + w - 140, y - 10, 120, 40 }, IC_PLUS, false, ui::ACCENT, "MORE", g_projPage + 1 < pages)) g_projPage++;
        }
        y += 34;
        for (int k = 0; k < per; k++) {
            int i = g_projPage * per + k;
            Rectangle br = { r.x + 20 + (k % 2) * (tw + 12), y + (k / 2) * 62, tw, 54 };
            if (i >= (int)list.size()) continue;
            if (IconButton(br, IC_OPEN, list[i] == g_projName, ui::ROSE, ui::Ellipsis(list[i], tw - 80).c_str())) OpenProject(list[i]);
        }
        y += 3 * 62 + 10;
        bool armed = GetTime() < g_delArm;
        if (IconButton({ r.x + 20, y, w - 40, 64 }, IC_TRASH, armed, ui::DANGER, armed ? "TAP AGAIN: DELETE EVERY PROJECT AND ITS CLIPS" : "DELETE ALL")) {
            if (armed) { g_delArm = 0; DeleteEverything(); } else g_delArm = GetTime() + 3;
        }
        y += 72;
        ui::Text(r.x + 20, y, ui::Ellipsis("Pocket saves by itself. DELETE ALL keeps exported videos + KO II UNDO.", w - 40), 20, ui::DIM);
    }
    if (IconButton({ r.x + w - 170, r.y + 12, 150, 56 }, IC_CLOSE, false, ui::ACCENT, "CLOSE")) g_phoneMenu = false;
    if (!g_eaten) for (auto& t : g_tp) if (!WasDown(t.id) && !CheckCollisionPointRec(t.p, r)) { g_phoneMenu = false; g_eaten = true; }
    g_eaten = true;
}

// ---------------------------------------------------------------- self test: a fake finger follows a script
struct FakeAct { int kind; float x, y; int frames; std::function<void()> fn; };   // 0 press, 1 release, 2 wait, 3 call, 4 wait for
static std::deque<FakeAct> g_fq;
static std::deque<std::function<bool()>> g_waits;
static int g_fid = 100;
static void QTap(std::function<Vector2()> at, int hold = 3) { g_fq.push_back({ 3, 0, 0, 1, [at] { Vector2 p = at(); g_fake = { { ++g_fid, p } }; } }); g_fq.push_back({ 2, 0, 0, hold, nullptr }); g_fq.push_back({ 1, 0, 0, 2, nullptr }); }
static void QWait(int frames) { g_fq.push_back({ 2, 0, 0, frames, nullptr }); }
static void QCall(std::function<void()> f) { g_fq.push_back({ 3, 0, 0, 1, std::move(f) }); }
static void QWaitFor(std::function<bool()> cond) { g_fq.push_back({ 4, 0, 0, 0, nullptr }); g_waits.push_back(std::move(cond)); }
static void RunFakeQueue() {
    while (!g_fq.empty()) {
        FakeAct& a = g_fq.front();
        if (a.kind == 1) { g_fake.clear(); if (--a.frames > 0) return; g_fq.pop_front(); return; }
        if (a.kind == 2) { if (--a.frames > 0) return; g_fq.pop_front(); return; }
        if (a.kind == 4) { if (!g_waits.empty() && !g_waits.front()()) return; if (!g_waits.empty()) g_waits.pop_front(); g_fq.pop_front(); continue; }
        auto f = a.fn; g_fq.pop_front(); if (f) f(); return;
    }
}
static void TestShot(const char* name) {
#if !defined(PLATFORM_ANDROID)
    Image img = LoadImageFromScreen();
    ExportImage(img, (g_test.out + "/" + name).c_str());
    UnloadImage(img);
#endif
    g_test.log += std::string("shot ") + name + "\n";
}
static void TLog(const std::string& s) {
#if defined(PLATFORM_WEB)
    printf("TEST: %s%s\n", g_testLog.c_str(), s.c_str());   // the browser's console (headless Edge prints it)
#endif
    g_test.log += g_testLog + s + "\n"; g_testLog.clear(); WriteAllFile(g_test.out + "/test_log.txt", g_test.log);
}
static Vector2 Center(Rectangle r) { return { r.x + r.width / 2, r.y + r.height / 2 }; }
static std::shared_ptr<AudioBuf> g_saveSnd;
static int PicPad() { return g_test.clips.size() > 4 ? 4 : 3; }   // a sound-only clip, if the test has one
static void TestScript() {
    QCall([] { std::lock_guard<std::mutex> l(g_pickM); for (auto& c : g_test.clips) g_picked.push_back(c); });
    QWait(10);
    QWaitFor([] { return g_jobs == 0; });
    QWait(30);
    QCall([] { g_playMode = false; });
    QCall([] { int n = 0; for (auto& p : g_pad) n += p.used && !p.loading; TLog("loaded pads: " + std::to_string(n) + " of " + std::to_string(g_test.clips.size())); TestShot("t_main.png"); });
    // pad 2 loops while held, pad 3 is on/off
    QCall([] { g_pad[1].snd.mode = PM_HOLD; g_pad[2].snd.mode = PM_TOGGLE; g_pad[0].snd.echo = 0.4f; g_pad[0].look.zoomPunch = true; g_pad[0].look.shake = true; for (int i = 0; i < 3; i++) PushPad(i); });
    QTap([] { return Center(g_main.bar[g_bi.rec]); });                        // REC
    QWait(20);
    for (int k = 0; k < 4; k++) { QTap([] { return Center(PadRect(g_main, 0)); }); QWait(12); }
    QTap([] { return Center(PadRect(g_main, 1)); }, 30);                 // held half a second
    QWait(6);
    QTap([] { return Center(PadRect(g_main, 2)); }); QWait(30); QTap([] { return Center(PadRect(g_main, 2)); });   // on ... off
    QWait(20);
    QCall([] {
        TestShot("t_rec.png");
        std::lock_guard<std::mutex> l(g_eng.m);
        int held = 0; for (auto& h : g_eng.seq()) if (h.len > 0) held++;
        int64_t step = g_eng.beatLen() / 4; bool q = true; for (auto& h : g_eng.seq()) q &= h.pos % step == 0;
        TLog("recorded hits: " + std::to_string(g_eng.seq().size()) + " (expect 6), with a length: " + std::to_string(held) + " (expect 2), on the 1/16 grid: " + (q ? "yes" : "NO"));
    });
    // the LOOP corner of pad 1: on for a while, then off (still recording)
    QTap([] { Rectangle r = PadRect(g_main, 0); return Vector2{ r.x + r.width - 20, r.y + r.height - 20 }; });
    QWait(40);
    QCall([] { std::lock_guard<std::mutex> l(g_eng.m); TLog(std::string("loop on: ") + (g_eng.looping[0] ? "YES" : "NO") + ", period " + std::to_string(g_eng.last[0].period) + " (1 bar = " + std::to_string(g_eng.beatLen() * 4) + ")"); });
    QCall([] { TestShot("t_loop.png"); });
    QTap([] { Rectangle r = PadRect(g_main, 0); return Vector2{ r.x + r.width - 20, r.y + r.height - 20 }; });
    QWait(5);
    QCall([] { std::lock_guard<std::mutex> l(g_eng.m); int lp = 0; int64_t len = 0; for (auto& h : g_eng.seq()) if (h.loop) { lp++; len = h.len; } TLog(std::string("loop off: ") + (!g_eng.looping[0] ? "YES" : "NO") + ", loop hits recorded " + std::to_string(lp) + " (expect 1), length " + std::to_string(len)); });
    QTap([] { return Center(g_main.bar[g_bi.rec]); });                        // REC off
    // pattern B: copy, then a song A B
    QTap([] { Rectangle pr = g_main.pats; float bw = (pr.width - 9 * 6) / 10; return Center({ pr.x + 8 * (bw + 6), pr.y, bw, pr.height }); });   // copy -> B
    QWait(5);
    QTap([] { Rectangle pr = g_main.pats; float bw = (pr.width - 9 * 6) / 10; return Center({ pr.x + 9 * (bw + 6), pr.y, bw, pr.height }); });   // SONG
    QTap([] { Rectangle pr = g_main.pats; float bw = (pr.width - 9 * 6) / 10; return Center({ pr.x, pr.y, bw, pr.height }); });                   // A
    QTap([] { Rectangle pr = g_main.pats; float bw = (pr.width - 9 * 6) / 10; return Center({ pr.x + (bw + 6), pr.y, bw, pr.height }); });        // B
    QCall([] { std::lock_guard<std::mutex> l(g_eng.m); TLog("pattern now " + std::string(1, (char)('A' + g_eng.cur)) + ", B has " + std::to_string(g_eng.pat[1].size()) + " hits, song chain " + std::to_string(g_eng.chain.size()) + " (expect 2)"); });
    QWait(10);
    QCall([] { TestShot("t_song.png"); });
    QTap([] { Rectangle pr = g_main.pats; float bw = (pr.width - 9 * 6) / 10; return Center({ pr.x + 9 * (bw + 6), pr.y, bw, pr.height }); });   // SONG off
    // layout: move pad 1's box with the finger
    QTap([] { return Center(g_main.bar[g_bi.layout]); });                       // layout mode
    QWait(5);
    QCall([] {
        Box01 b = g_pad[0].look.box; TLog("box before " + std::to_string(b.x) + "," + std::to_string(b.y));
        int W, H; OutputSize(W, H); Rectangle pv = { g_main.preview.x, g_main.preview.y, g_main.preview.width, g_main.preview.height - 64 };
        float k = std::min(pv.width / W, pv.height / H); Rectangle d = { std::floor(pv.x + (pv.width - W * k) / 2), std::floor(pv.y + (pv.height - H * k) / 2), W * k, H * k };
        g_fake = { { 555, { d.x + (b.x + b.w * 0.4f) * d.width, d.y + (b.y + b.h * 0.4f) * d.height } } };
    });
    for (int i = 0; i < 8; i++) QCall([] { g_fake[0].p.x += 10; g_fake[0].p.y += 4; });
    QCall([] { g_fake.clear(); });
    QWait(3);
    QCall([] { Box01 b = g_pad[0].look.box; TLog("box after drag " + std::to_string(b.x) + "," + std::to_string(b.y) + " (moved right/down)"); TestShot("t_layout.png"); });
    QTap([] { return Center(g_main.bar[g_bi.layout]); });                       // layout off
    // the EDIT corner opens the editor even for a "while held" pad (pad 2)
    QTap([] { Rectangle r = PadRect(g_main, 1); return Vector2{ r.x + r.width - 20, r.y + 20 }; });
    QWait(10);
    QCall([] { TLog(std::string("edit corner on a held pad opened the editor: ") + (g_screen == EDIT && g_edit == 1 ? "YES" : "NO")); g_screen = MAIN; });
    QWait(5);
    // MIX: mute pad 4
    QTap([] { return Center(g_main.bar[g_bi.mix]); });
    QWait(5);
    QTap([] { Rectangle r = PadRect(g_main, 3); return Vector2{ r.x + r.width / 4, r.y + r.height / 2 - 14 }; });
    QWait(5);
    QCall([] { TestShot("t_mix.png"); std::lock_guard<std::mutex> l(g_eng.m); TLog(std::string("mix: pad 4 muted ") + (g_pad[3].snd.mute && !g_eng.audible(3) ? "YES" : "NO")); });
    QTap([] { return Center(g_main.bar[g_bi.mix]); });
    QCall([] { g_pad[3].snd.mute = false; PushPad(3); });
    // scenes: B gets its own boxes
    QCall([] { g_scenes = true; for (auto& sc : g_scene) for (int i = 0; i < NPAD; i++) sc[i] = g_pad[i].look.box; std::lock_guard<std::mutex> l(g_eng.m); g_eng.cur = 1; });
    QCall([] { g_layoutMode = true; g_selBox = -1; });
    QWait(3);
    QCall([] { ApplyLayout(6); });   // ROWS, only in B
    QWait(3);
    QCall([] { TestShot("t_sceneB.png"); TLog("scene A pad 1 box w " + std::to_string(g_scene[0][0].w) + ", scene B pad 1 box w " + std::to_string(g_scene[1][0].w) + " (different)"); g_layoutMode = false; std::lock_guard<std::mutex> l(g_eng.m); g_eng.cur = 0; });
    // PLAY mode: the corners play the pad (no editor), a LOOP pad turns on and off
    QTap([] { return Center(g_main.bar[g_bi.mode]); });
    QWait(3);
    QCall([] { g_pad[3].snd.mode = PM_LOOP; PushPad(3); TLog(std::string("play mode on, bar without layout / mix: ") + (g_playMode && g_bi.layout < 0 && g_bi.mix < 0 ? "YES" : "NO")); });
    QTap([] { Rectangle r = PadRect(g_main, 1); return Vector2{ r.x + r.width - 20, r.y + 20 }; });
    QWait(10);
    QCall([] { TLog(std::string("play mode: edit corner did not open the editor: ") + (g_screen == MAIN ? "YES" : "NO")); });
    QTap([] { return Center(PadRect(g_main, 3)); });
    QWait(8);
    QWait(30);
    QCall([] { TestShot("t_playmode.png"); std::lock_guard<std::mutex> l(g_eng.m); TLog(std::string("LOOP pad on after a tap: ") + (g_eng.looping[3] ? "YES" : "NO") + " (clock " + std::to_string(g_eng.clock - g_eng.last[3].clock) + " of period " + std::to_string(g_eng.last[3].period) + ")"); });
    QTap([] { return Center(PadRect(g_main, 3)); });
    QWait(8);
    QCall([] { std::lock_guard<std::mutex> l(g_eng.m); TLog(std::string("LOOP pad off after a second tap: ") + (!g_eng.looping[3] ? "YES" : "NO")); });
    QTap([] { return Center(g_main.bar[g_bi.mode]); });
    QWait(3);
    QCall([] { g_pad[3].snd.mode = PM_ONESHOT; PushPad(3); TLog(std::string("back to edit mode: ") + (!g_playMode && g_bi.layout > 0 ? "YES" : "NO")); });
    // a picture for pad 4 (its sound stays), then back
    QCall([] { g_saveSnd = g_pad[PicPad()].full; g_picFor = PicPad(); std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(g_test.clips[0]); });
    QWait(5);
    QWaitFor([] { return g_jobs == 0; });
    QWait(5);
    QCall([] { TestShot("t_picture.png"); TLog(std::string("picture on pad " + std::to_string(PicPad() + 1) + (g_pad[PicPad()].full ? " (a sound)" : "") + ": ") + (g_pad[PicPad()].pic == g_test.clips[0] && g_pad[PicPad()].fn > 0 && g_pad[PicPad()].full == g_saveSnd ? "YES" : "NO") + ", frames " + std::to_string(g_pad[PicPad()].fn)); });
    QCall([] { ClearPicture(PicPad()); });
    QWaitFor([] { return g_jobs == 0; });
    QWait(5);
    QCall([] { TLog(std::string("picture removed: ") + (g_pad[PicPad()].pic.empty() && (g_pad[PicPad()].fn > 0) == g_pad[PicPad()].mi.hasV ? "YES" : "NO")); });
#if !defined(PLATFORM_WEB)
    // the phone's things: MIDI, tilt / shake, live camera pad (a made-up picture), auto-chop
    QCall([] { std::lock_guard<std::mutex> l(g_eng.m); g_testN = (int)g_eng.last[1].count; });
    QCall([] { PushMidi(true, KoNote(1), 100); });
    QWait(10);
    QCall([] { PushMidi(false, KoNote(1), 0); std::lock_guard<std::mutex> l(g_eng.m); TLog(std::string("MIDI: the KO II's A8 note played pad A8: ") + ((int)g_eng.last[1].count > g_testN ? "YES" : "NO")); });
    QCall([] { g_phone.tilt = true; g_phone.shake = true; g_acc[0] = 7.5f; g_acc[1] = 6.5f; g_acc[2] = 0; });
    QWait(5);
    QCall([] { float lp; { std::lock_guard<std::mutex> l(g_eng.m); lp = g_eng.masterLp; } TLog("tilt: filter at " + std::to_string((int)lp) + " Hz (below 20000: " + (lp < 19000 ? "YES" : "NO") + ")"); g_acc[0] = 20; g_acc[1] = 15; g_acc[2] = 9; });
    QWait(3);
    QCall([] { bool rp; { std::lock_guard<std::mutex> l(g_eng.m); rp = g_eng.repeatOn; } TestShot("t_motion.png"); TLog(std::string("shake: repeat ") + (rp ? "YES" : "NO")); g_acc[0] = 0; g_acc[1] = 9.81f; g_acc[2] = 0; g_phone.tilt = g_phone.shake = false; });
    QWait(30);
    QCall([] { g_phoneMenu = true; });
    QWait(5);
    QCall([] { TestShot("t_phone.png"); g_phoneMenu = false; });
    QCall([] { AddCameraPad(-1, false); std::vector<uint8_t> f(160 * 120 * 3); for (int y = 0; y < 120; y++) for (int x = 0; x < 160; x++) { uint8_t* q = &f[((size_t)y * 160 + x) * 3]; q[0] = (uint8_t)(x * 255 / 159); q[1] = (uint8_t)(y * 255 / 119); q[2] = 160; } CamPushRGB(f.data(), 160, 120); });
    QWait(5);
    QCall([] { TLog("camera pad " + std::to_string(g_camPad + 1) + " shows the camera: " + (g_camPad >= 0 && g_pad[g_camPad].fn > 0 ? "YES" : "NO")); });
    QCall([] { int n = 0; for (auto& p : g_pad) n += p.used; g_testN = n; AutoChop(0); });
    QWait(5);
    QWaitFor([] { return g_jobs == 0; });
    QWait(10);
    QCall([] { g_rackUser = kRackPresets[0].s; g_fxPreset = 0; g_screen = FX; });
    QWait(40);
    QCall([] { TestShot("t_fx.png"); TLog(std::string("VIDEO FX shader ready: ") + (g_rackLive.ready ? "YES" : "NO")); g_rackUser = kRackPresets[4].s; g_rackUser.beatZoom = true; g_rackUser.beatPreset = 1; });
    QWait(40);
    QCall([] { TestShot("t_fx2.png"); g_screen = MAIN; });
    QCall([] { int n = 0; for (auto& p : g_pad) n += p.used; TLog("auto-chop of pad 1: " + std::to_string(n - g_testN) + " new pads"); TestShot("t_chop.png"); });
#endif
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
    // MIDI in: notes (running status) through the note map; the KO II clock followed; samples to a made-up KO II
    QCall([] { std::lock_guard<std::mutex> l(g_eng.m); g_testN = (int)(g_eng.last[1].count + g_eng.last[2].count); });
    QCall([] { const uint8_t b[] = { 0x90, (uint8_t)KoNote(1), 100, (uint8_t)KoNote(2), 90, 0x80, (uint8_t)KoNote(1), 0 }; MidiIoReceive(b, (int)sizeof(b)); });
    QWait(10);
    QCall([] { std::lock_guard<std::mutex> l(g_eng.m); TLog(std::string("KO II pads A8 + A9 (running status) played Pocket A8 and A9: ") + ((int)(g_eng.last[1].count + g_eng.last[2].count) >= g_testN + 2 ? "YES" : "NO")); });
    QCall([] {
        std::vector<ClockEvt> ev; double t = HostTime() - 2, per = 60.0 / 140 / 24;
        ev.push_back({ 0xFA, t });
        for (int k = 1; k <= 96; k++) ev.push_back({ 0xF8, t + k * per });
        g_clockMode = 1; ClockFollow(ev); g_clockMode = 0;
        double bpm; bool pl; { std::lock_guard<std::mutex> l(g_eng.m); bpm = g_eng.bpm; pl = g_eng.playing; }
        char b[160]; snprintf(b, sizeof(b), "following the KO II clock at 140: tempo %.1f, playing %s", bpm, pl ? "YES" : "NO"); TLog(b);
        SetTempo(120); TempoChanged();
    });
    QCall([] { g_fakeKo = true; std::remove(KoUndoPath().c_str()); Ko2SendPads({ 0, 1 }, true); });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { std::string st; for (auto& x : g_fk.sets) st += " " + std::to_string(x.first) + "=" + x.second; TLog("KO II (made up) pads assigned:" + st + " | undo saved: " + (Ko2HasUndo() ? "YES" : "NO")); g_fk.sets.clear(); Ko2Undo(); });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { std::string st; for (auto& x : g_fk.sets) st += " " + std::to_string(x.first) + "=" + x.second; std::string dl; for (int d : g_fk.deleted) dl += " " + std::to_string(d);
               TLog("KO II (made up) UNDO:" + st + " | deleted slots:" + dl + " (expect 4 6) | undo left: " + (Ko2HasUndo() ? "YES" : "NO") + " | " + g_ko.msg); });
    // KO II -> Pocket: group B (keys 1-6 have sound 600, cut in 6 parts)
    QCall([] { g_fk.sets.clear(); for (int k = 0; k < GPADS; k++) ClearPad(GPADS + k); Ko2Read(GPADS, 2 * GPADS, true); });
    QWaitFor([] { return g_ko.step == 0; });
    QWait(5);
    QWaitFor([] { return g_jobs == 0; });
    QWait(5);
    QCall([] { int n = 0; std::string lens; for (int k = 0; k < GPADS; k++) { Pad& p = g_pad[GPADS + k]; if (p.used && p.full) { n++; char b[16]; snprintf(b, sizeof(b), " %.3f", p.out - p.in); lens += b; } }
               TLog("KO II -> Pocket group B: " + std::to_string(n) + " pads (expect 6), lengths" + lens + " (expect 0.085 each), name '" + g_koName[GPADS] + "' slot " + std::to_string(g_koSym[GPADS]) + ", pages read " + std::to_string(g_fk.getPages) + " | " + g_ko.msg); });
    // groups: a KO II pad of group C shows group C; Pocket's A-D picks the KO II's group
    QCall([] { g_koFollow = true; g_group = 0; PushMidi(true, KoNote(2 * GPADS + 4), 100); PushMidi(false, KoNote(2 * GPADS + 4), 0); });
    QWait(6);
    QCall([] { TLog(std::string("KO II note of group C -> Pocket group: ") + (char)('A' + g_group) + " (expect C)"); g_fk.sets.clear(); g_koLeadGroup = true; SetGroup(1, true); });
    QWait(3);
    QWaitFor([] { return g_ko.step == 0 && g_ko.wantGroup < 0; });
    QCall([] { std::string st; for (auto& x : g_fk.sets) st += " " + std::to_string(x.first) + "=" + x.second; TLog("Pocket group B -> KO II:" + st + " (expect 3100={\"active\":3300})"); g_koLeadGroup = false; });
    QCall([] { g_phoneMenu = true; g_menuTab = 2; });
    QWait(5);
    QCall([] { TestShot("t_ko2_samples.png"); g_menuTab = 1; });
    QWait(3);
    QCall([] { TestShot("t_ko2_midi.png"); g_phoneMenu = false; });
    // CHOP 12 into group D + the KO II
    QCall([] { g_fk.files.clear(); ChopToGroup(0, 3, true); });
    QWait(3);
    QWaitFor([] { return g_ko.step == 0; });
    QWait(5);
    QCall([] { int n = 0; for (int k = 0; k < GPADS; k++) n += g_pad[3 * GPADS + k].used; TLog("CHOP into group D: " + std::to_string(n) + " pads (expect 12), sent to the KO II: " + std::to_string(g_fk.files.size()) + " | " + g_ko.msg); TestShot("t_chop.png");
               ClearPad(0 + 3 * GPADS); for (int k = 0; k < GPADS; k++) ClearPad(3 * GPADS + k); for (int k = 0; k < GPADS; k++) ClearPad(GPADS + k); SetGroup(0, false); });
    QCall([] {
        std::string fl; for (auto& f : g_fk.files) fl += " slot " + std::to_string(f.first) + " " + f.second + ";";
        TLog("KO II (made up): " + g_ko.msg + " |" + fl + " frames " + (g_fk.badFrame ? "BAD" : "ok") + " | metadata " + g_fk.meta);
    });
    // WITH AUDIO FX: the same pad with echo + crush + tune, sent raw and sent with its effects
    QCall([] {
        PadSound keep = g_pad[0].snd; int tk = g_pad[0].tune;
        g_pad[0].snd.echo = 0.6f; g_pad[0].snd.crush = 0.6f; g_pad[0].snd.reverse = false; g_pad[0].tune = 7; PushPad(0);
        auto raw = Ko2Pcm(g_pad[0]), fx = Ko2PcmFx(0);
        double ra = 0, fa = 0; size_t m = std::min(raw.size(), fx.size()) / 2, diff = 0;
        for (size_t k = 0; k < m; k++) { int16_t a = (int16_t)(raw[k * 2] | (raw[k * 2 + 1] << 8)), b = (int16_t)(fx[k * 2] | (fx[k * 2 + 1] << 8)); diff += a != b; }
        char t[260]; snprintf(t, sizeof(t), "WITH AUDIO FX: raw %.2f s, with fx %.2f s (expect longer: echo tail, shorter: +7 tune), samples different %.0f %% (expect most)",
            raw.size() / 2 / 46875.0, fx.size() / 2 / 46875.0, m ? 100.0 * diff / m : 0.0);
        TLog(t);
        g_fk.files.clear(); g_koWithFx = true; Ko2SendPads({ 0 }, true);
        g_pad[0].snd = keep; g_pad[0].tune = tk;
    });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { g_koWithFx = false; PushPad(0); TLog("WITH AUDIO FX sent to the (made up) KO II: " + g_ko.msg); g_fk.padSym.clear(); std::remove(KoUndoPath().c_str()); });
    // a long YouTube name: shortened to 16 (the number of the chop kept); a refused name: a short one, and the pad still gets it
    QCall([] { g_fk.padSym.clear(); g_fk.names.clear(); std::remove(KoUndoPath().c_str()); g_testName = g_pad[0].name; g_pad[0].name = "yt_F_oWtyiaIIo_0 long name 12"; Ko2SendPads({ 0 }, true); });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { std::string n; for (auto& x : g_fk.names) n += " '" + x + "'";
               TLog("KO II long name: sent" + n + " (expect 16 chars, '... 12'), " + std::to_string(g_ko.assigned) + " on pads (expect 1) | " + g_ko.msg);
               g_fk.names.clear(); g_fk.refuseNames = true; Ko2SendPads({ 0 }, true); });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { std::string n; for (auto& x : g_fk.names) n += " '" + x + "'"; std::string u; for (auto& x : Ko2LoadUndo()) u += " " + std::to_string(x.first);
               TLog("KO II refused the name: tried" + n + ", " + std::to_string(g_ko.assigned) + " on pads (expect 1), undo" + u + " | " + g_ko.msg);
               g_fk.refuseNames = false; g_pad[0].name = g_testName; g_fk.padSym.clear(); std::remove(KoUndoPath().c_str()); });
    // the pads are read back: a KO II that does not take the change is reported (and tried again)
    QCall([] { g_fk.padSym.clear(); std::remove(KoUndoPath().c_str()); g_fk.ignoreSet = true; Ko2SendPads({ 0 }, true); });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { g_fk.ignoreSet = false; int sets = 0; for (auto& x : g_fk.sets) sets += x.first == 3201 && x.second.find("\"sym\"") != std::string::npos;
               TLog("KO II kept its old sound: tried " + std::to_string(sets) + " times, " + std::to_string(g_ko.assigned) + " on pads (expect 0) | " + g_ko.msg + " | log " + (std::ifstream(g_data + "ko2_log.txt") ? "written" : "MISSING"));
               g_fk.sets.clear(); Ko2SendPads({ 0, 1 }, true); });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { TLog("KO II normal: " + std::to_string(g_ko.assigned) + " on pads (expect 2) | " + g_ko.msg); g_fk.padSym.clear(); std::remove(KoUndoPath().c_str()); });
    // a sound the KO II refuses: the others still go, the message says which one, UNDO knows what went in
    QCall([] { std::remove(KoUndoPath().c_str()); g_fk.files.clear(); g_fk.refuseFid = 6; Ko2SendPads({ 0, 1, 2 }, true); });
    QWaitFor([] { return g_ko.step == 0; });
    QCall([] { g_fk.refuseFid = -1; std::string u; for (auto& x : Ko2LoadUndo()) u += " " + std::to_string(x.first);
               TLog("KO II refused one: files written " + std::to_string(g_fk.files.size()) + " (expect 2), undo entries" + u + " (expect 3201 3203 -4 -7) | " + g_ko.msg); std::remove(KoUndoPath().c_str()); });
    // the switch on KO II: Pocket silent, each hit goes to the KO II as its pad's note
    QCall([] { { std::lock_guard<std::mutex> l(g_eng.m); g_eng.playing = false; g_eng.recording = false; } g_fk.notes.clear(); g_koSound = true; });
    QWait(3);
    QCall([] { TriggerPad(1, true); });
    QWait(8);
    QCall([] { TriggerPad(1, false); });
    QWait(8);
    QCall([] { std::string ns; for (auto& x : g_fk.notes) ns += " [" + x + "]"; bool sil; { std::lock_guard<std::mutex> l(g_eng.m); sil = g_eng.silent; } TestShot("t_kosound.png");
               TLog("KO II sound: notes out" + ns + " (expect on/off " + std::to_string(KoNote(1)) + "), Pocket silent: " + (sil ? "YES" : "NO")); g_koSound = false; });
    QCall([] { g_phoneMenu = true; g_menuTab = 1; });
    QWait(5);
    QCall([] { TestShot("t_ko2.png"); g_phoneMenu = false; g_menuTab = 0; });
#endif
    // editor: long press pad 1, every tab
    QTap([] { return Center(PadRect(g_main, 0)); }, 50);
    QWait(30);
    QCall([] { TLog(std::string("long press opened the editor: ") + (g_screen == EDIT ? "YES" : "NO") + ", scrub frames " + std::to_string(g_pad[0].sn)); TestShot("t_edit_sound.png"); });
    QCall([] { g_tab = 1; }); QWait(5); QCall([] { TestShot("t_edit_audio.png"); });
    QCall([] { g_tab = 2; }); QWait(5); QCall([] { TestShot("t_edit_look.png"); });
    QCall([] { g_tab = 3; g_pad[0].look.lumaKey = 1; g_pad[0].look.shape = 1; g_pad[0].look.outline = 6; }); QWait(5); QCall([] { TestShot("t_edit_key.png"); });
    QCall([] { g_screen = MAIN; g_pad[0].look.lumaKey = 0; });
#if defined(PLATFORM_WEB)
    // LIVE TAKE: play the pads while it records the video and the sound
    QCall([] { g_screen = MAIN; TakeStart(); TLog(std::string("live take started: ") + (g_take ? "YES" : "NO")); });
    for (int k = 0; k < 4; k++) { QTap([k] { return Center(PadRect(g_main, k % 3)); }); QWait(20); }
    QWait(30);
    QCall([] { int64_t fr = g_takeFrames; TakeStop(); TLog(std::string("live take: ") + (g_exp.ok ? "OK" : "FAILED") + ", " + std::to_string(fr) + " frames, " + std::to_string(g_takeAudio / (double)PSR).substr(0, 4) + " s of sound"); js_call("testVerify", g_exp.path.c_str()); });
#endif
    // COPY PAD -> PASTE, and the GLITCH effects make sound
    QCall([] { g_screen = MAIN; ClearPad(47); PastePad(0, 47); });
    QWait(3);
    QCall([] { TLog(std::string("PASTE pad A7 into DE: ") + (g_pad[47].used && g_pad[47].full == g_pad[0].full && g_pad[47].in == g_pad[0].in ? "YES" : "NO") + ", picture frames " + std::to_string(g_pad[47].fn)); });
    QCall([] {
        Engine e; e.bpm = 120;
        auto test = [&](const char* name, std::function<void(PadSound&)> set) {
            PadSound s = g_pad[0].snd; s.a = g_eng.pad[0].a; s.rev = g_eng.pad[0].rev; s.mode = PM_ONESHOT; s.loop = false; s.stutter = 0; set(s);
            { std::lock_guard<std::mutex> l(e.m); e.pad[0] = s; e.voices.clear(); e.spawn(0, 1, 0, 0, false); }
            std::vector<float> out(44100 * 2); double rms = 0; for (int b = 0; b < 44100; b += 441) e.render(out.data() + b * 2, 441);
            for (float x : out) rms += x * x; rms = std::sqrt(rms / out.size());
            char b2[120]; snprintf(b2, sizeof(b2), "%s rms %.3f; ", name, rms); return std::string(b2);
        };
        std::string r = test("plain", [](PadSound&) {}) + test("granular", [](PadSound& s) { s.grainMs = 80; s.grainDens = 0.7f; s.grainSpray = 0.5f; s.grainPitch = 5; s.grainRev = 0.3f; })
                      + test("shuffle", [](PadSound& s) { s.shuffle = 0.8f; }) + test("tape+wobble", [](PadSound& s) { s.tapeStop = 0.6f; s.wobble = 0.7f; })
                      + test("ring+drop+skip", [](PadSound& s) { s.ring = 0.5f; s.dropout = 0.5f; s.skip = 0.7f; });
        TLog("GLITCH: " + r + (g_eng.pad[0].a ? "" : "(pad 1 has no sound!)"));
    });
    // a PNG and a GIF with transparency (made by the test script next to the clips): whole (FIT) and see-through
    QCall([] { std::string d = g_test.clips.empty() ? "" : g_test.clips[0].substr(0, g_test.clips[0].find_last_of("/\\") + 1);
               std::string png = g_test.out + "/alpha.png", gif = g_test.out + "/alpha.gif";
               if (std::ifstream(png)) { ClearPad(10); ClearPad(11); g_group = 0; g_pickFor = 10; { std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(png); } } });
    QWait(3);
    QCall([] { std::string gif = g_test.out + "/alpha.gif"; if (std::ifstream(gif)) { g_pickFor = 11; std::lock_guard<std::mutex> l(g_pickM); g_picked.push_back(gif); } });
    QWait(5);
    QWaitFor([] { return g_jobs == 0; });
    QWait(5);
    QCall([] {
        Pad& a = g_pad[10]; Pad& b = g_pad[11];
        auto see = [](const Pad& p) { int clear = 0; for (uint8_t x : p.alpha) clear += x < 128; return clear; };
        char t[300]; snprintf(t, sizeof(t), "TRANSPARENT: PNG alpha %s (%d see-through px), fit %d, tex RGBA %s | GIF alpha %s (%d px, %d frames), fit %d",
            a.alpha.empty() ? "NO" : "yes", see(a), a.look.fit, a.tex.id && a.tex.format == PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 ? "yes" : "not yet",
            b.alpha.empty() ? "NO" : "yes", see(b), b.fn, b.look.fit);
        TLog(t);
        g_screen = MAIN; g_groupVideo = true; SetGroup(0, false); g_layoutMode = true; g_rackUser.on = false; ApplyLayout(0);
    });
    QWait(8);
    QCall([] { TestShot("t_layers.png"); g_layerScroll = 0; });
    // LAYERS: a finger drags the GIF's handle (pad 11) to the top of the list = in front + cell 1
    static float rowY0 = 0, rowY = 0, handleX = 0;
    QCall([] {
        auto v = LayerList(); int n = (int)(std::find(v.begin(), v.end(), 11) - v.begin());
        Rectangle area = { g_main.pads.x - 8, g_main.pads.y - 4, g_main.pads.width + 16, g_main.pads.height + 8 };
        g_layerScroll = std::max(0.0f, n * 70.0f - 140);   // its row in sight
        handleX = area.x + 8 + 22; rowY0 = area.y + 40 + 32; rowY = rowY0 + n * 70 - g_layerScroll;
    });
    QWait(2);
    QCall([] { auto v = LayerList(); int n = (int)(std::find(v.begin(), v.end(), 11) - v.begin()); rowY = rowY0 + n * 70 - g_layerScroll; g_fake = { { 777, { handleX, rowY } } }; });
    QWait(2);
    for (int k = 1; k <= 8; k++) QCall([k] { g_fake = { { 777, { handleX, rowY + (rowY0 - 22 - rowY) * k / 8.0f } } }; });
    QWait(120);   // held at the top edge: the list scrolls up to the first place
    QCall([] { g_fake.clear(); });
    QWait(3);
    QCall([] {
        auto v = LayerList(); int top = v.empty() ? -1 : v[0]; int at = -1; for (int k = 0; k < NPAD; k++) if (g_order[k] == 11) at = k;
        Box01 bx = g_pad[11].look.box;
        char t[260]; snprintf(t, sizeof(t), "LAYERS drag: top of the list = pad %d (expect 12), drawn last of the group: %s, its box %.2f,%.2f (expect cell 1, 0.00,0.00)", top + 1,
            [&] { for (int k = at + 1; k < NPAD; k++) if (g_order[k] / GPADS == 0 && g_pad[g_order[k]].used && g_pad[g_order[k]].fn > 0) return "NO"; return "YES"; }(), bx.x, bx.y);
        TLog(t);
        PadLook L; TLog(std::string("NOT PLAYING default: ") + (L.idle == 2 ? "HIDDEN" : "not hidden"));
    });
    // the chosen layer (pad 12, chosen by its handle) is the only one the canvas moves: a drag that starts on pad 1's box moves pad 12
    static Box01 b1, b12;
    QCall([] { g_selBox = 11; b1 = BoxRef(0, CurPattern()); b12 = BoxRef(11, CurPattern());
               Rectangle d = g_canvasDst; g_fake = { { 888, { d.x + (b1.x + b1.w * 0.5f) * d.width, d.y + (b1.y + b1.h * 0.5f) * d.height } } }; });
    for (int k = 1; k <= 6; k++) QCall([k] { Rectangle d = g_canvasDst; g_fake = { { 888, { d.x + (b1.x + b1.w * 0.5f) * d.width + k * 10.0f, d.y + (b1.y + b1.h * 0.5f) * d.height + k * 5.0f } } }; });
    QCall([] { g_fake.clear(); });
    QWait(3);
    QCall([] { Box01 n1 = BoxRef(0, CurPattern()), n12 = BoxRef(11, CurPattern());
        char t[260]; snprintf(t, sizeof(t), "ONLY THE CHOSEN LAYER MOVES: pad 12 moved %s (%.3f,%.3f -> %.3f,%.3f), pad 1 stayed %s",
            (n12.x != b12.x || n12.y != b12.y) ? "YES" : "NO", b12.x, b12.y, n12.x, n12.y, (n1.x == b1.x && n1.y == b1.y && n1.w == b1.w) ? "YES" : "NO");
        TLog(t);
        BoxRef(11, CurPattern()) = { 2.0f, -1.5f, 0.02f, 0.02f }; g_layerScroll = 0; g_selBox = -1; });   // lost: off the video and tiny
    QWait(2);
    QTap([] {   // the RECENTER button of its row (pad 12 is the top of the list now)
        auto v = LayerList(); int n = (int)(std::find(v.begin(), v.end(), 11) - v.begin());
        Rectangle area = { g_main.pads.x - 8, g_main.pads.y - 4, g_main.pads.width + 16, g_main.pads.height + 8 };
        Rectangle box = { area.x + 8, area.y + 40, area.width - 16, area.height - 48 };
        float bw = 42, bx = box.x + box.width - (bw + 6) * 4;
        return Vector2{ bx + (bw + 6) * 3 + bw / 2, box.y + n * 70 + 32 - g_layerScroll }; });
    QWait(3);
    QCall([] { Box01 b = BoxRef(11, CurPattern());
        char t[200]; snprintf(t, sizeof(t), "RECENTER a lost layer: box %.2f,%.2f %.2fx%.2f (expect 0.42,0.42 0.15x0.15, inside the video), chosen %s", b.x, b.y, b.w, b.h, g_selBox == 11 ? "YES" : "NO");
        TLog(t);
        g_selBox = -1; g_layerScroll = 0; });
    // the row's own buttons, tapped by a finger: the down arrow, FIT / FILL, and the row (choose)
    auto rowPt = [](int col) {   // col 1 = down arrow, 2 = FIT/FILL, -1 = its name (the row of pad 12)
        auto v = LayerList(); int n = (int)(std::find(v.begin(), v.end(), 11) - v.begin());
        Rectangle area = { g_main.pads.x - 8, g_main.pads.y - 4, g_main.pads.width + 16, g_main.pads.height + 8 };
        Rectangle box = { area.x + 8, area.y + 40, area.width - 16, area.height - 48 };
        float bw = 42, bx = box.x + box.width - (bw + 6) * 4, y = box.y + n * 70 + 32 - g_layerScroll;
        return col < 0 ? Vector2{ box.x + 66, y } : Vector2{ bx + (bw + 6) * col + bw / 2, y };   // -1: its number cell
    };
    static int fit0 = 0;
    QCall([] { fit0 = g_pad[11].look.fit; });
    QTap([rowPt] { return rowPt(1); });   // down arrow
    QWait(3);
    QTap([rowPt] { return rowPt(2); });   // FIT / FILL
    QWait(3);
    QTap([rowPt] { return rowPt(-1); });  // the row: chosen
    QWait(3);
    QCall([] { auto v = LayerList(); int at = (int)(std::find(v.begin(), v.end(), 11) - v.begin());
        char t[220]; snprintf(t, sizeof(t), "LAYER BUTTONS by finger: down arrow -> place %d (expect 2), FIT/FILL %d -> %d (expect changed), row tap chose it: %s", at + 1, fit0, g_pad[11].look.fit, g_selBox == 11 ? "YES" : "NO");
        TLog(t);
        g_selBox = -1; g_layoutMode = false; });
    // VIDEO PER GROUP: the live video follows the group picked on screen, the song's video the group of the last hit
    QCall([] { g_screen = MAIN; g_groupVideo = true; SetGroup(0, false); TriggerPad(0, true); });
    QWait(10);
    QCall([] {
        TriggerPad(0, false); SetGroup(2, true);
        LastHit last[NPAD]; int64_t now; { std::lock_guard<std::mutex> l(g_eng.m); for (int i = 0; i < NPAD; i++) last[i] = g_eng.last[i]; now = g_eng.clock; }
        int live = VideoGroup(last, now, 1), song = VideoGroup(last, now, 0);
        TLog(std::string("VIDEO PER GROUP: live after picking C -> ") + (char)('A' + live) + " (expect C), the song's video -> " + (char)('A' + song) + " (expect A)");
        SetGroup(0, false); g_layoutMode = true;
    });
    QWait(5);
    QCall([] { TestShot("t_groupvideo.png"); g_layoutMode = false; });
    // export the song
    QCall([] { g_screen = EXPORT; g_expSong = true; });
    QWait(5);
    QCall([] { TestShot("t_export_screen.png"); g_test.t0 = GetTime(); ExportStart(); });
    QWait(5);
    QWaitFor([] { return !g_exp.on; });
    QCall([] { char b[300]; snprintf(b, sizeof(b), "export %s in %.1fs (%d frames): %s", g_exp.ok ? "OK" : "FAILED", GetTime() - g_test.t0, g_exp.total, g_exp.path.c_str()); TLog(b); TestShot("t_export.png"); SaveProject();
#if defined(PLATFORM_WEB)
        js_call("testVerify", g_exp.path.c_str());
#endif
    });
    // projects: SAVE AS, NEW, OPEN, DELETE ALL (in the test's own folder)
    QCall([] {
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
        g_fakeKo = false;
#endif
        g_testN = 0; for (auto& p : g_pad) g_testN += p.used; SaveProjectAs("Test A"); NewProject(); });
    QWait(3);
    QCall([] { int n = 0; for (auto& p : g_pad) n += p.used; auto v = ListProjects(); std::string l; for (auto& x : v) l += " [" + x + "]";
               TLog("NEW: " + g_projName + ", pads " + std::to_string(n) + " (expect 0), projects" + l); OpenProject("Test A"); });
    QWait(5);
    QWaitFor([] { return g_jobs == 0; });
    QWait(5);
    QCall([] { int n = 0; for (auto& p : g_pad) n += p.used; TLog("OPEN Test A: " + g_projName + ", pads " + std::to_string(n) + " (expect " + std::to_string(g_testN) + ")"); g_phoneMenu = true; g_menuTab = 3; });
    QWait(5);
    QCall([] { TestShot("t_project.png"); g_phoneMenu = false; g_nameText = "Song 2"; g_nameOn = true; });
    QWait(5);
    QCall([] { TestShot("t_name.png"); g_nameOn = false; DeleteEverything(); });
    QWait(3);
    QCall([] { int n = 0; for (auto& p : g_pad) n += p.used; auto v = ListProjects(); std::string l; for (auto& x : v) l += " [" + x + "]";
               TLog("DELETE ALL: pads " + std::to_string(n) + " (expect 0), projects" + l + " (expect [My project]), exports kept: " + (std::filesystem::exists(g_data + "exports") ? "YES" : "NO"));
#if defined(PLATFORM_ANDROID)
        g_screen = MAIN; g_fakeOn = false; g_test.on = false;
#else
        g_test.step = 99;
#endif
    });
}

// ---------------------------------------------------------------- one frame
static bool Frame() {
#if defined(PLATFORM_WEB)
    { int ww = js_win_w(), wh = js_win_h(); if (ww > 0 && wh > 0 && (ww != GetScreenWidth() || wh != GetScreenHeight())) SetWindowSize(ww, wh); }
#endif
        float sw = (float)GetScreenWidth(), sh = (float)GetScreenHeight();
        g_portrait = sh > sw;   // the phone turned: the whole layout follows
        if (!g_portrait) { LW = std::max(1600.0f, 720 * sw / sh); LH = 720; }
        else { LW = 720; LH = std::max(1280.0f, 720 * sh / sw); }
        g_scale = std::min(sw / LW, sh / LH);
        g_off = { (sw - LW * g_scale) / 2, (sh - LH * g_scale) / 2 };
        PollTouches();
        g_eaten = false;
        ApplyPicked();
        ApplyResults();
        PhoneStep();
        if (g_test.on) { if (g_test.step == 0) { g_test.step = 1; TestScript(); } RunFakeQueue(); }
        if (g_test.step == 99) return false;
#if !defined(PLATFORM_ANDROID)
        static const int kp[GPADS] = { KEY_KP_7, KEY_KP_8, KEY_KP_9, KEY_KP_4, KEY_KP_5, KEY_KP_6, KEY_KP_1, KEY_KP_2, KEY_KP_3, KEY_KP_DECIMAL, KEY_KP_0, KEY_KP_ENTER };
        static const int kt[GPADS] = { KEY_SEVEN, KEY_EIGHT, KEY_NINE, KEY_FOUR, KEY_FIVE, KEY_SIX, KEY_ONE, KEY_TWO, KEY_THREE, KEY_PERIOD, KEY_ZERO, KEY_ENTER };
        if ((g_screen == MAIN || g_screen == FX) && !g_nameOn) {
            for (int g = 0; g < NGROUP; g++) if (IsKeyPressed(KEY_F1 + g)) SetGroup(g, true);
            for (int k = 0; k < GPADS; k++) {
                int i = g_group * GPADS + k;
                if (IsKeyPressed(kp[k]) || IsKeyPressed(kt[k])) TriggerPad(i, true);
                if (IsKeyReleased(kp[k]) || IsKeyReleased(kt[k])) TriggerPad(i, false);
            }
        }
#endif
        if (IsKeyPressed(KEY_BACK) || IsKeyPressed(KEY_ESCAPE)) {
            if (g_importMenu) g_importMenu = false;
            else if (g_screen == EDIT) { g_screen = MAIN; ReloadFrames(g_edit); PushPad(g_edit); Dirty(); }
            else if (g_screen == EXPORT && !g_exp.on) g_screen = MAIN;
            else if (g_screen == FX) g_screen = MAIN;
            else if (g_layoutMode || g_editMode) g_layoutMode = g_editMode = false;
        }
        if (g_saveAt > 0 && GetTime() > g_saveAt) { g_saveAt = 0; SaveProject(); }
        { static int lastMic = 0; int m = g_micState; if (m == 1 && lastMic != 1) g_micStart = GetTime(); lastMic = m; }
        // the pictures of the whole clip only live while its editor is open
        for (int i = 0; i < NPAD; i++) if ((g_screen != EDIT || i != g_edit) && g_pad[i].sn > 0) {
            Pad& q = g_pad[i]; q.scrub.clear(); q.scrub.shrink_to_fit(); q.sn = 0; if (q.scrubTex.id) { UnloadTexture(q.scrubTex); q.scrubTex.id = 0; }
        }

        LastHit last[NPAD]; int64_t now;
        int curPat;
        { std::lock_guard<std::mutex> l(g_eng.m); for (int i = 0; i < NPAD; i++) last[i] = g_eng.last[i]; now = g_eng.clock; curPat = g_eng.cur; if (g_eng.songEnded) { g_eng.songEnded = false; } }
        int W, H; OutputSize(W, H);
        if (g_view_rt.id && g_view_rt.texture.width == W && g_view_rt.texture.height == H) {
            BeginTextureMode(g_view_rt);
            Compose(last, now, W, H, curPat, g_layoutMode ? 2 : 1);
            EndTextureMode();
#if !defined(PLATFORM_WEB)
            if (g_rackUser.on && g_rackLive.ready) {   // VIDEO FX over the whole picture
                RackBeat bt;
                { std::lock_guard<std::mutex> l(g_eng.m); bt.playing = g_eng.playing; bt.beatsPerBar = g_eng.beats; bt.beat = (double)(g_eng.pass * g_eng.loopLen() + g_eng.pos) / std::max<int64_t>(1, g_eng.beatLen()); if (!g_eng.playing) bt.beat = (double)g_eng.clock / std::max<int64_t>(1, g_eng.beatLen()); }
                Texture2D& o = g_rackLive.process(g_view_rt.texture, W, H, GetFrameTime(), GetTime(), bt, g_rackUser);
                BeginTextureMode(g_view_rt); Rack::Blit(o, W, H); EndTextureMode();
            }
#endif
        }
        ExportStep();
        TakeStep(last, now, curPat);

        BeginDrawing();
        ClearBackground(ui::BG);
        g_cam = Camera2D{}; g_cam.zoom = g_scale; g_cam.offset = g_off;
        BeginMode2D(g_cam);
        // a menu on top gets the fingers; the screen under it is drawn without them
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
        bool overlay = g_importMenu || g_micState == 1 || g_phoneMenu || g_grabPick || g_nameOn || g_ytOn;
#elif defined(PLATFORM_ANDROID)
        bool overlay = g_importMenu || g_micState == 1 || g_phoneMenu || g_nameOn || g_ytOn;
#else
        bool overlay = g_importMenu || g_micState == 1 || g_phoneMenu || g_nameOn;
#endif
        std::vector<TouchPt> realTp = g_tp;
        if (overlay) g_tp.clear();
        if (g_screen == MAIN) DrawMain(last, now);
        else if (g_screen == EDIT) DrawEdit(last, now);
        else if (g_screen == FX) DrawFx();
        else DrawExport();
        if (overlay) {
            g_tp = realTp; g_eaten = false;
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
            if (g_grabPick) DrawGrabPick(); else
#endif
#if !defined(PLATFORM_WEB)
            if (g_ytOn && !g_nameOn) DrawYouTube(); else
#endif
            if (g_nameOn) DrawNameEntry(); else if (g_micState == 1) DrawMicOverlay(); else if (g_phoneMenu) DrawPhoneMenu(); else DrawImportMenu();
        }
        if (g_grabState == 1) {   // back in the app while another app is being grabbed
            Rectangle gb = { (LW - std::min(LW - 40, 760.0f)) / 2, 100, std::min(LW - 40, 760.0f), 90 };
            ui::Box(gb, Color{ 60, 10, 20, 235 }); DrawRectangleLinesEx(gb, 2, ui::DANGER);
            ui::Text(gb.x + 20, gb.y + 16, "GRABBING ANOTHER APP...", 20, ui::TEXT);
            ui::Text(gb.x + 20, gb.y + 50, "go to it and play, or stop now", 20, ui::DIM);
            if (IconButton({ gb.x + gb.width - 200, gb.y + 12, 186, 66 }, IC_STOP, true, ui::DANGER, "STOP")) StopGrab();
        }
        {   // the phone moving the mix
            bool rp; float mlp; { std::lock_guard<std::mutex> l(g_eng.m); rp = g_eng.repeatOn; mlp = g_eng.masterLp; }
            if (rp || mlp < 19000) {
                char mb[48]; if (rp) snprintf(mb, sizeof(mb), "REPEAT"); else snprintf(mb, sizeof(mb), "FILTER %.1fk", mlp / 1000);
                Rectangle mr = { 16, LH - 46, ui::TextW(mb) + 24, 36 };
                ui::Box(mr, rp ? ui::ROSE : ui::ACCENT); ui::TextCenter(mr, mb, 20, ui::INK);
            }
        }
        if (!g_toast.empty() && GetTime() < g_toastUntil) {
            float tw = std::min(LW - 40, ui::TextW(g_toast) + 40);
            Rectangle r = { (LW - tw) / 2, LH - 70, tw, 50 };
            ui::Box(r, Color{ 0, 0, 0, 220 }); DrawRectangleLinesEx(r, 2, ui::ACCENT);
            ui::TextCenter(r, ui::Ellipsis(g_toast, tw - 20), 20, ui::TEXT);
        }
        if (g_jobs > 0) ui::Text(LW - 240, LH - 30, "loading clips...", 20, ui::ACCENT2);
        EndMode2D();
        EndDrawing();
        return true;
}
#if defined(PLATFORM_WEB)
EM_JS(void, js_test_done, (), { Module.PP.testDone(); });
static void WebFrame() { if (!Frame()) { emscripten_cancel_main_loop(); js_test_done(); } }
#endif

// ---------------------------------------------------------------- main
int main(int argc, char** argv) {
    for (int i = 0; i < NPAD; i++) g_order[i] = NPAD - 1 - i;   // pad 1 in front (LAYERS: top = front)
    DefaultNoteMap();
    InitPadColors();
#if defined(PLATFORM_WEB)
    (void)argc; (void)argv;
    g_data = "/data/";   // the browser's storage (IndexedDB), mounted by pocket.js before main
    mkdir("/data", 0755); mkdir("/data/media", 0755); mkdir("/data/exports", 0755);
    {   // self test: index.html?test (clips listed in _test/clips.txt, put in /test by pocket.js)
        std::string list;
        if (ReadAllFile("/test/clips.txt", list)) {
            g_test.on = true; g_fakeOn = true; g_test.out = "/test";
            std::stringstream ss(list); std::string line;
            while (std::getline(ss, line)) { while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back(); if (!line.empty()) g_test.clips.push_back("/test/" + line); }
            g_data = "/test/data/"; mkdir("/test/data", 0755); mkdir("/test/data/exports", 0755);
        }
    }
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(std::max(320, js_win_w()), std::max(320, js_win_h()), "Pinguus Pocket");
#elif !defined(PLATFORM_ANDROID)
    std::vector<std::string> args = plat::Args(argc, argv);
    std::string exe = plat::ExeDir();
    g_data = exe + "pocket_data/";
    bool standing = false;
    if (args.size() >= 2 && (args[0] == "--test" || args[0] == "--test-portrait")) { g_test.on = true; standing = args[0] == "--test-portrait"; g_test.out = args[1]; g_test.clips.assign(args.begin() + 2, args.end()); g_data = g_test.out + "/data/"; g_fakeOn = true; }
    plat::MakeDirs(g_data);
    if (plat::Exists(exe + "ffmpeg\\bin\\ffmpeg.exe")) { g_ffmpeg = exe + "ffmpeg\\bin\\ffmpeg.exe"; g_ffprobe = exe + "ffmpeg\\bin\\ffprobe.exe"; }
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT);
    if (standing) InitWindow(450, 1000, "Pinguus Pocket"); else InitWindow(1600, 720, "Pinguus Pocket");
#else
    (void)argc; (void)argv;
    InitWindow(0, 0, "Pinguus Pocket");
    g_data = std::string(GetAndroidApp()->activity->internalDataPath) + "/";
    mkdir(g_data.c_str(), 0755);
    {   // self test: a list of clips in files/test/clips.txt (debug builds, copied with adb run-as)
        std::string list;
        bool got = ReadAllFile(g_data + "test/clips.txt", list);
        if (got) {
            g_test.on = true; g_fakeOn = true; g_test.out = g_data + "test";
            std::stringstream ss(list); std::string line;
            while (std::getline(ss, line)) { while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back(); if (!line.empty()) g_test.clips.push_back(line); }
            g_data = g_test.out + "/data/"; mkdir(g_data.c_str(), 0755);
        }
    }
#endif
    SetTargetFPS(60);
    SetExitKey(0);
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
    { Image ic = LoadImageFromMemory(".png", kLogoPng, kLogoPngSize); if (ic.data) { SetWindowIcon(ic); UnloadImage(ic); } }   // the window's icon
#endif
    LoadIcons();
    g_look.load();
#if !defined(PLATFORM_WEB)
    g_rackLive.load(); g_rackExp.load();
#endif
    InitAudioDevice();
#if defined(PLATFORM_WEB)
    SetAudioStreamBufferSizeDefault(2048);   // the browser plays it on the page's thread
#else
    SetAudioStreamBufferSizeDefault(512);
#endif
    static AudioStream stream; stream = LoadAudioStream(PSR, 32, 2);
    SetAudioStreamCallback(stream, AudioCB);
    PlayAudioStream(stream);
#if !defined(PLATFORM_ANDROID) && !defined(PLATFORM_WEB)
    if (args.size() >= 2 && args[0] == "--ko2-probe") {   // read-only check of the KO II: is it there, how many sounds
        std::string log;
        MidiIoStart();
        double t0 = GetTime(); bool started = false;
        while (!WindowShouldClose() && GetTime() - t0 < 25) {
            PhoneStep();
            if (!started && GetTime() - t0 > 1.5) {   // (probe)
                log += "MIDI out: " + (MidiOutName().empty() ? std::string("(none)") : MidiOutName()) + "\n";
                log += std::string("KO II found: ") + (Ko2Present() ? "YES" : "NO") + "\n";
                if (Ko2Present() && args.size() >= 3 && args[2] == "space") {   // read only: how much the sounds take
                    bool ok; std::string why;
                    KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                    double total = 0; int n = 0; std::vector<std::pair<uint32_t, int>> big;
                    for (int page = 0; page < 60; page++) {
                        std::vector<uint8_t> r = { 0x04 }; be16(r, page); be16(r, 1000);
                        std::vector<uint8_t> pl = KoCallBlocking(r, ok, why);
                        if (!ok || pl.size() <= 2) break;
                        for (size_t o = 2; o + 7 <= pl.size();) { int fid = (pl[o] << 8) | pl[o + 1]; uint32_t sz = ((uint32_t)pl[o + 3] << 24) | ((uint32_t)pl[o + 4] << 16) | ((uint32_t)pl[o + 5] << 8) | pl[o + 6]; size_t e = o + 7; while (e < pl.size() && pl[e] != 0) e++;
                            if (fid >= 1 && fid <= 999) { total += sz; n++; big.push_back({ sz, fid }); } o = e + 1; }
                    }
                    std::sort(big.rbegin(), big.rend());
                    char b2[200]; snprintf(b2, sizeof(b2), "%d sounds, %.1f MB (%.0f s at 46875 mono)\n", n, total / 1048576.0, total / 93750.0); log += b2;
                    for (size_t k = 0; k < big.size() && k < 8; k++) log += "  slot " + std::to_string(big[k].second) + ": " + std::to_string(big[k].first / 1024) + " KB\n";
                    std::vector<int> recent; for (auto& x : big) if (x.second >= 900) recent.push_back(x.second);
                    g_ko.msg = "space done";
                } else if (Ko2Present() && args.size() >= 3 && args[2] == "lentest") {   // (user approved) test tones into FREE slots, each deleted right after: which length does the KO II refuse?
                    bool ok; std::string why;
                    auto init = [&] { std::vector<uint8_t> pl = KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                        if (pl.size() >= 5) { uint32_t chunk = ((uint32_t)pl[1] << 24) | ((uint32_t)pl[2] << 16) | ((uint32_t)pl[3] << 8) | pl[4]; int body = (int)chunk - 6, avail = body - 1 - 11; g_ko.putBytes = avail > 11 ? std::max(1, avail - avail / 8) : 433; } };
                    init();
                    log += "page bytes " + std::to_string(g_ko.putBytes) + "\n";
                    std::vector<int> used;
                    for (int page = 0; page < 40; page++) {
                        std::vector<uint8_t> r = { 0x04 }; be16(r, page); be16(r, 1000);
                        std::vector<uint8_t> pl = KoCallBlocking(r, ok, why);
                        if (!ok || pl.size() <= 2) break;
                        for (size_t o = 2; o + 7 <= pl.size();) { int fid = (pl[o] << 8) | pl[o + 1]; size_t e = o + 7; while (e < pl.size() && pl[e] != 0) e++; if (fid >= 1 && fid <= 999) used.push_back(fid); o = e + 1; }
                    }
                    int slot = 999; while (slot > 1 && std::find(used.begin(), used.end(), slot) != used.end()) slot--;
                    log += "sounds " + std::to_string(used.size()) + ", test slot " + std::to_string(slot) + "\n";
                    std::vector<int> secsList; for (size_t k = 3; k < args.size(); k++) secsList.push_back(std::atoi(args[k].c_str()));
                    if (secsList.empty()) secsList = { 10, 20, 30, 40 };
                    for (int secs : secsList) {
                        std::vector<uint8_t> pcm((size_t)secs * 46875 * 2);
                        for (size_t i = 0; i < pcm.size() / 2; i++) { int16_t v = (int16_t)(std::sin(i * 0.06) * 6000); pcm[i * 2] = (uint8_t)(v & 0xFF); pcm[i * 2 + 1] = (uint8_t)((v >> 8) & 0xFF); }
                        std::string res = std::to_string(secs) + " s (" + std::to_string(pcm.size()) + " bytes): ";
                        char node[16]; snprintf(node, sizeof(node), "%03d.pcm", slot);
                        std::vector<uint8_t> r = { 0x02, 0x00, 0x05 }; be16(r, slot); be16(r, 1000); be32(r, (uint32_t)pcm.size());
                        for (const char* c = node; *c; c++) r.push_back((uint8_t)*c); r.push_back(0);
                        KoCallBlocking(r, ok, why, 15);
                        if (!ok) { res += "OPEN refused: " + why; log += res + "\n"; init(); continue; }
                        size_t off = 0; int page = 0; double tp = GetTime();
                        while (ok && off < pcm.size()) {
                            size_t n = std::min<size_t>(g_ko.putBytes, pcm.size() - off);
                            std::vector<uint8_t> d = { 0x02, 0x01 }; be16(d, page);
                            d.insert(d.end(), pcm.begin() + off, pcm.begin() + off + n);
                            KoCallBlocking(d, ok, why, 15);
                            if (!ok) res += "DATA page " + std::to_string(page) + " (byte " + std::to_string(off) + ") refused: " + why;
                            off += n; page++;
                        }
                        if (ok) { std::vector<uint8_t> e = { 0x02, 0x01 }; be16(e, page); KoCallBlocking(e, ok, why, 15); res += ok ? "uploaded in " + std::to_string(GetTime() - tp).substr(0, 5) + " s" : "END refused: " + why; }
                        WaitTime(0.1); init();
                        std::vector<uint8_t> del = { 0x06 }; be16(del, slot); bool dok; std::string dwhy; KoCallBlocking(del, dok, dwhy);
                        res += dok ? " | deleted" : " | delete: " + dwhy;
                        log += res + "\n";
                        init();
                    }
                    g_ko.msg = "lentest done";
                } else if (Ko2Present() && args.size() >= 3 && args[2] == "nametest") {   // (user approved) a tiny sound in a free slot with names of 14..20 characters, deleted after
                    bool ok; std::string why;
                    auto init = [&] { KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why); };
                    init();
                    int slot = 998;
                    for (int len : { 14, 15, 16, 17, 18, 20 }) {
                        std::vector<uint8_t> pcm(4000, 0);
                        std::vector<uint8_t> r = { 0x02, 0x00, 0x05 }; be16(r, slot); be16(r, 1000); be32(r, (uint32_t)pcm.size());
                        char node[16]; snprintf(node, sizeof(node), "%03d.pcm", slot); for (const char* c = node; *c; c++) r.push_back((uint8_t)*c); r.push_back(0);
                        KoCallBlocking(r, ok, why, 15);
                        std::string res = std::to_string(len) + " chars: ";
                        if (!ok) { log += res + "open refused " + why + "\n"; init(); continue; }
                        for (int page = 0; page < 11 && ok; page++) { std::vector<uint8_t> d = { 0x02, 0x01 }; be16(d, page); size_t off = (size_t)page * 433; if (off < pcm.size()) d.insert(d.end(), pcm.begin() + off, pcm.begin() + std::min(pcm.size(), off + 433)); KoCallBlocking(d, ok, why, 15); if (off >= pcm.size()) break; }
                        WaitTime(0.1); init();
                        std::string nm; for (int i = 0; i < len; i++) nm += (char)('a' + i % 26);
                        std::string js = "{\"samplerate\":46875,\"channels\":1,\"format\":\"s16\",\"name\":\"" + nm + "\"}";
                        std::vector<uint8_t> m = { 0x07, 0x01 }; be16(m, slot); m.insert(m.end(), js.begin(), js.end()); m.push_back(0);
                        KoCallBlocking(m, ok, why);
                        res += ok ? "name OK" : "name refused (" + why + ")";
                        std::string back = KoMetaGet(slot, ok, why); size_t k = back.find("\"name\":\""); if (k != std::string::npos) res += " stored '" + back.substr(k + 8, back.find('"', k + 8) - k - 8) + "'";
                        std::vector<uint8_t> del = { 0x06 }; be16(del, slot); bool dok; std::string dw; KoCallBlocking(del, dok, dw);
                        res += dok ? " | deleted" : " | delete: " + dw;
                        log += res + "\n";
                        init();
                    }
                    g_ko.msg = "nametest done";
                } else if (Ko2Present() && args.size() >= 5 && args[2] == "chopko") {   // (user approved) a clip -> CHOP 12 INTO GROUP g + KO II, like the editor's button (test folder)
                    g_data = args[1] + "/data/"; plat::MakeDirs(g_data);
                    int g = std::atoi(args[3].c_str());
                    StartLoad(47, args[4]);
                    double tl = GetTime();
                    while (GetTime() - tl < 60) { ApplyPicked(); ApplyResults(); if (!g_pad[47].loading && g_jobs == 0) break; BeginDrawing(); ClearBackground(BLACK); EndDrawing(); }
                    log += "clip loaded: " + std::string(g_pad[47].full ? "yes" : "NO") + ", " + std::to_string(g_pad[47].full ? g_pad[47].full->frames / (double)PSR : 0.0).substr(0, 5) + " s of sound\n";
                    double tc = GetTime();
                    ChopToGroup(47, g, true);
                    while (g_ko.step && GetTime() - tc < 300) { PhoneStep(); ApplyResults(); BeginDrawing(); ClearBackground(BLACK); EndDrawing(); }
                    log += "chop + send took " + std::to_string(GetTime() - tc).substr(0, 5) + " s: " + g_ko.msg + "\n";
                    for (int k = 0; k < GPADS; k++) { Pad& pd = g_pad[g * GPADS + k]; char bb[160]; snprintf(bb, sizeof(bb), "  pocket %c%s: %.3f-%.3f s -> KO slot %d\n", 'A' + g, kKoLabel[k], pd.in, pd.out, g_koSym[g * GPADS + k]); log += bb; }
                } else if (args.size() >= 3 && args[2] == "ytdl") {   // a random YouTube video (or args[3]) downloaded with yt-dlp (downloads!)
                    g_data = args[1] + "/data/"; plat::MakeDirs(g_data);
                    double tn = GetTime();
                    if (args.size() >= 4) { std::lock_guard<std::mutex> l(g_ytM); g_ytId = YtIdOf(args[3]); g_ytStart = YtStartOf(args[3]); }
                    else { RandomYouTube(); while (g_netBusy && GetTime() - tn < 240) WaitTime(0.1); }
                    std::string id; double st; { std::lock_guard<std::mutex> l(g_ytM); id = g_ytId; st = g_ytStart; log += "video: " + id + " | " + g_ytTitle + " | start " + std::to_string(st) + "\n"; }
                    tn = GetTime();
                    DownloadYouTube(id, st);
                    std::string last;
                    while (g_netBusy && GetTime() - tn < 400) { { std::lock_guard<std::mutex> l(g_ytM); if (g_ytMsg != last) { last = g_ytMsg; if (last.find('%') == std::string::npos || last.find("100") != std::string::npos) log += "msg: " + last + "\n"; } } WaitTime(0.1); }
                    { std::lock_guard<std::mutex> l(g_ytM); log += "end: " + g_ytMsg + " (" + std::to_string(GetTime() - tn).substr(0, 5) + " s)\n"; }
                    { std::lock_guard<std::mutex> l(g_pickM); for (auto& f : g_picked) { MediaInfo mi; bool ok = MediaProbe(f, mi); std::vector<float> au; bool a2 = mi.hasA && MediaAudio(f, 3, au); std::vector<uint8_t> rgb; int w = 0, h = 0, n = 0; bool fr = mi.hasV && MediaFrames(f, 0, 1, 256, 8, rgb, w, h, n);
                        char bb[400]; snprintf(bb, sizeof(bb), "file %s: read %s, %dx%d, %.0f s, sound %s, frames %d (%dx%d)\n", f.c_str(), ok ? "ok" : "NO", mi.w, mi.h, mi.dur, a2 ? "ok" : "no", n, w, h); log += bb; } }
                    g_ko.msg = "ytdl done";
                } else if (args.size() >= 3 && args[2] == "net") {   // RANDOM from the Internet Archive + a random YouTube id (downloads!)
                    g_data = args[1] + "/data/"; plat::MakeDirs(g_data);
                    double tn = GetTime();
                    RandomArchive();
                    while (g_netBusy && GetTime() - tn < 240) { { std::lock_guard<std::mutex> l(g_phoneM); if (!g_jToast.empty()) { log += "toast: " + g_jToast + "\n"; g_jToast.clear(); } } WaitTime(0.1); }
                    { std::lock_guard<std::mutex> l(g_pickM); for (auto& f : g_picked) { MediaInfo mi; bool ok = MediaProbe(f, mi); std::vector<float> a; bool au = mi.hasA && MediaAudio(f, 5, a); char b[300]; snprintf(b, sizeof(b), "archive file %s: read %s, video %d, sound %s (%.1f s read), %.0f s long, start file %s\n", f.c_str(), ok ? "ok" : "NO", mi.hasV, au ? "ok" : "no", a.size() / 88200.0, mi.dur, plat::Exists(f + ".start") ? "yes" : "no"); log += b; } }
                    log += "archive took " + std::to_string(GetTime() - tn).substr(0, 5) + " s\n";
                    tn = GetTime();
                    RandomYouTube();
                    while (g_netBusy && GetTime() - tn < 240) WaitTime(0.1);
                    { std::lock_guard<std::mutex> l(g_ytM); log += "youtube: id " + g_ytId + " | " + g_ytTitle + " | " + g_ytMsg + " (" + std::to_string(GetTime() - tn).substr(0, 5) + " s)\n"; }
                    g_ko.msg = "net done";
                } else if (Ko2Present() && args.size() >= 4 && args[2] == "setgroup") {   // (user approved) the group on the KO II: g for 6 s, then back to what it was
                    int g = std::atoi(args[3].c_str());
                    bool ok; std::string why;
                    KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                    int proj = JsonInt(KoMetaGet(2000, ok, why), "active");
                    std::string before = KoMetaGet(proj + 100, ok, why);
                    log += "before: " + before + "\n";
                    int was = JsonInt(before, "active");
                    auto setTo = [&](int node) {
                        std::string js = "{\"active\":" + std::to_string(node) + "}";
                        std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, proj + 100); r.insert(r.end(), js.begin(), js.end()); r.push_back(0);
                        KoCallBlocking(r, ok, why);
                        log += "set " + js + (ok ? " ok" : " FAILED " + why) + ", read back: " + KoMetaGet(proj + 100, ok, why) + "\n";
                    };
                    if (proj >= 3000 && was >= 3200) {
                        setTo(proj + 200 + g * 100);
                        double tw = GetTime(); while (GetTime() - tw < 6) { MidiIoPoll(); WaitTime(0.05); }
                        setTo(was);
                    }
                    g_ko.msg = "setgroup done";
                } else if (Ko2Present() && args.size() >= 4 && args[2] == "bring") {   // read only on the KO II: its pad names, and (bring) one group into a test folder
                    g_data = args[1] + "/data/"; plat::MakeDirs(g_data);
                    int g = std::atoi(args[3].c_str());
                    Ko2Read(0, NPAD, false);
                    while (g_ko.step && GetTime() - t0 < 120) { PhoneStep(); BeginDrawing(); ClearBackground(BLACK); EndDrawing(); }
                    for (int i = 0; i < NPAD; i++) if (g_koSym[i] > 0) log += std::string(1, (char)('A' + i / GPADS)) + kKoLabel[i % GPADS] + " = slot " + std::to_string(g_koSym[i]) + " " + g_koName[i] + "\n";
                    log += "names: " + g_ko.msg + "\n";
                    double tb = GetTime();
                    Ko2Read(g * GPADS, g * GPADS + GPADS, true);
                    while (g_ko.step && GetTime() - t0 < 300) { PhoneStep(); BeginDrawing(); ClearBackground(BLACK); EndDrawing(); }
                    log += "bring took " + std::to_string(GetTime() - tb).substr(0, 5) + " s: " + g_ko.msg + "\n";
                    double tl = GetTime();
                    while (GetTime() - tl < 30) { ApplyResults(); if (g_jobs == 0 && GetTime() - tl > 1) break; BeginDrawing(); ClearBackground(BLACK); EndDrawing(); }
                    for (int k = 0; k < GPADS; k++) { Pad& p = g_pad[g * GPADS + k]; if (p.used) { char b[200]; snprintf(b, sizeof(b), "pocket %c%s: %s %.3f s%s\n", 'A' + g, kKoLabel[k], p.name.c_str(), p.full ? p.out - p.in : 0.0, p.full ? "" : " (NOT LOADED)"); log += b; } }
                } else if (Ko2Present() && args.size() >= 4 && args[2] == "readget") {   // read only: group nodes + the first pages of a sound
                    int sl = std::atoi(args[3].c_str());
                    bool ok; std::string why;
                    KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                    int proj = JsonInt(KoMetaGet(2000, ok, why), "active");
                    log += "project " + std::to_string(proj) + "\n";
                    for (int fid : { proj + 100, proj + 200, proj + 300 }) log += "meta " + std::to_string(fid) + ": " + KoMetaGet(fid, ok, why) + "\n";
                    log += "slot meta: " + KoMetaGet(sl, ok, why) + "\n";
                    auto hex = [](const std::vector<uint8_t>& v, size_t n) { std::string o; char b[4]; for (size_t i = 0; i < v.size() && i < n; i++) { snprintf(b, 4, "%02x ", v[i]); o += b; } return o; };
                    std::vector<uint8_t> r = { 0x03, 0x00 }; be16(r, sl); be32(r, 0);
                    std::vector<uint8_t> pl = KoCallBlocking(r, ok, why);
                    log += "GET open ok=" + std::to_string(ok) + " " + why + " len=" + std::to_string(pl.size()) + ": " + hex(pl, 40) + "\n";
                    for (int pg = 0; pg < 3 && ok; pg++) {
                        std::vector<uint8_t> q = { 0x03, 0x01 }; be16(q, pg);
                        std::vector<uint8_t> d = KoCallBlocking(q, ok, why);
                        log += "GET page " + std::to_string(pg) + " ok=" + std::to_string(ok) + " " + why + " len=" + std::to_string(d.size()) + ": " + hex(d, 16) + "\n";
                    }
                    KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                    g_ko.msg = "readget done";
                } else if (Ko2Present() && args.size() >= 5 && args[2] == "cleanup") {   // read the open project's 48 pads; delete slots from..to if no pad uses them
                    int a0 = std::atoi(args[3].c_str()), a1 = std::atoi(args[4].c_str());
                    bool ok; std::string why;
                    KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                    int proj = JsonInt(KoMetaGet(2000, ok, why), "active");
                    std::vector<int> inUse;
                    for (int g = 0; g < 4 && proj >= 3000; g++) for (int k = 1; k <= 12; k++) {
                        int fid = proj + 200 + g * 100 + k;
                        std::string js = KoMetaGet(fid, ok, why);
                        int sym = JsonInt(js, "sym"); inUse.push_back(sym);
                        if (g == 0 && k <= 6) log += "pad " + std::to_string(fid) + ": " + js + "\n";
                    }
                    for (int sl = a0; sl <= a1; sl++) {
                        std::string meta = KoMetaGet(sl, ok, why);
                        bool used = std::find(inUse.begin(), inUse.end(), sl) != inUse.end();
                        log += "slot " + std::to_string(sl) + " " + meta.substr(0, 140) + (used ? " IN USE: kept" : "");
                        if (!used && !meta.empty()) {
                            std::vector<uint8_t> r = { 0x06 }; be16(r, sl);
                            KoCallBlocking(r, ok, why);
                            log += ok ? " -> deleted" : " -> not deleted (" + why + ")";
                        }
                        log += "\n";
                    }
                    g_ko.msg = "cleanup done";
                } else if (Ko2Present() && args.size() >= 3 && (args[2] == "sendall" || args[2] == "undo")) {   // the PC project's pads to their KO II pads / UNDO
                    if (args[2] == "undo") Ko2Undo();
                    else {
                        LoadProject();
                        double tl = GetTime();
                        while (GetTime() - tl < 60) { ApplyPicked(); ApplyResults(); bool busy = g_jobs > 0; for (auto& pd : g_pad) busy |= pd.loading; if (!busy && GetTime() - tl > 1) break; BeginDrawing(); ClearBackground(BLACK); EndDrawing(); }
                        std::vector<int> all; for (int i = 0; i < NPAD; i++) if (g_pad[i].used && g_pad[i].full) all.push_back(i);
                        if (args.size() > 3) { all.clear(); for (size_t k = 3; k < args.size(); k++) all.push_back(std::atoi(args[k].c_str())); }
                        log += "pads with sound: " + std::to_string(all.size()) + "\n";
                        Ko2SendPads(all, true);
                    }
                    while (g_ko.step && GetTime() - t0 < 120) { PhoneStep(); BeginDrawing(); ClearBackground(BLACK); EndDrawing(); }
                    for (auto& bk : g_ko.backup) log += "backup " + std::to_string(bk.first) + " " + bk.second + "\n";
                } else if (Ko2Present() && args.size() >= 5 && args[2] == "metafile") {   // fid, a file with the JSON to merge (restoring a pad)
                    int fid = std::atoi(args[3].c_str());
                    std::string js; ReadAllFile(args[4], js);
                    while (!js.empty() && (js.back() == '\n' || js.back() == '\r' || js.back() == ' ')) js.pop_back();
                    bool ok; std::string why;
                    KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                    log += "pad before: " + KoMetaGet(fid, ok, why) + "\n";
                    std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, fid); r.insert(r.end(), js.begin(), js.end()); r.push_back(0);
                    KoCallBlocking(r, ok, why);
                    log += std::string("set: ") + (ok ? "ok" : why) + "\n";
                    log += "pad after: " + KoMetaGet(fid, ok, why) + "\n";
                    g_ko.msg = "metadata done";
                } else if (Ko2Present() && args.size() >= 6 && args[2] == "assign") {   // group (0-3), pad (1-12, top-down), slot: one pad of the OPEN project
                    int g = std::atoi(args[3].c_str()), pd = std::atoi(args[4].c_str()), slot = std::atoi(args[5].c_str());
                    bool ok; std::string why;
                    KoCallBlocking({ 0x01, 0x01, 0x00, 0x40, 0x00, 0x00 }, ok, why);
                    std::string act = KoMetaGet(2000, ok, why);
                    int proj = JsonInt(act, "active");
                    log += "projects node: " + act + " (" + why + ")" + "\n";
                    if (proj >= 3000) {
                        int fid = proj + 200 + g * 100 + pd;
                        std::string before = KoMetaGet(fid, ok, why);
                        log += "pad " + std::to_string(fid) + " before: " + before + "\n";
                        std::string js = "{\"sym\":" + std::to_string(slot) + "}";
                        std::vector<uint8_t> r = { 0x07, 0x01 }; be16(r, fid); r.insert(r.end(), js.begin(), js.end()); r.push_back(0);
                        KoCallBlocking(r, ok, why);
                        log += std::string("set sym: ") + (ok ? "ok" : why) + "\n";
                        log += "pad after: " + KoMetaGet(fid, ok, why) + "\n";
                    }
                    g_ko.msg = "assign done";
                } else if (Ko2Present() && args.size() >= 5 && args[2] == "cc") {   // a controller to every channel (the mute test)
                    int cc = std::atoi(args[3].c_str()), val = std::atoi(args[4].c_str());
                    for (int ch = 0; ch < 16; ch++) { uint8_t m[3] = { (uint8_t)(0xB0 | ch), (uint8_t)cc, (uint8_t)val }; MidiSend(m, 3); }
                    g_ko.msg = "sent CC" + std::to_string(cc) + " = " + std::to_string(val) + " on channels 1-16";
                } else if (Ko2Present() && args.size() >= 3 && args[2] == "send") {   // one made-up test sound to the first FREE slot
                    Pad& p = g_pad[15];
                    p.used = true; p.name = "POCKET TEST";
                    p.full = std::make_shared<AudioBuf>();
                    int n = PSR * 2 / 5; p.full->frames = n; p.full->d.assign((size_t)n * 2 + 4, 0.0f);
                    for (int i = 0; i < n; i++) { float e = std::exp(-6.0f * i / n), v = 0.6f * e * std::sin(6.2831853f * (880.0f - 400.0f * i / n) * i / PSR); p.full->d[i * 2] = p.full->d[i * 2 + 1] = v; }
                    p.in = 0; p.out = n / (double)PSR;
                    Ko2SendPads({ 15 }, false);
                } else if (Ko2Present()) Ko2List();
                started = true;
            }
            if (started && !g_ko.step) break;
            BeginDrawing(); ClearBackground(BLACK); EndDrawing();
        }
        log += "result: " + g_ko.msg + "\n";
        { std::lock_guard<std::mutex> l(g_phoneM); log += "notes heard: " + std::to_string(g_midiQ.size()) + "\n"; }
        log += PcMidiList();
        WriteAllFile(args[1] + "/ko2_probe.txt", log);
        PcMidiStop();
        CloseAudioDevice();
        CloseWindow();
        return 0;
    }
#endif
    for (int i = 0; i < NPAD; i++) g_koSym[i] = -1;
    InitProjectName();
    if (!g_test.on) LoadProject();
    if (g_camPad >= 0) StartCamera(g_camFront);
#if !defined(PLATFORM_WEB)
    if (!g_test.on) MidiIoStart();
#endif

#if defined(PLATFORM_WEB)
    emscripten_set_main_loop(WebFrame, 0, 1);
#else
    while (!WindowShouldClose() && Frame()) {}
#endif
    SaveProject();
    UnloadAudioStream(stream);
    CloseAudioDevice();
    CloseWindow();
    return 0;
}
