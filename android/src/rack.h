// rack.h — VIDEO FX of Pinguus Pocket (the phone; not the web): a rack over the whole
// video, after the boxes are drawn. Original code, in the spirit of feedback video
// synths and glitch cams:
//   pass 1 (fed back): TIME (slit-scan, echo, stutter, shuffle from the last 16
//          frames kept small in a 4x4 atlas) + FEEDBACK (the last output, zoomed,
//          turned, moved, hue-shifted, warped by brightness, mixed back in)
//   pass 2 (not fed back): COLOR (color maps, channel swap, acid posterize,
//          rainbow) + BEAT (zoom pulse, flash, negative on the beat)
// Presets can change by themselves every bar. Rates are per second, so the phone
// (60 fps) and the video export (30 fps) look the same.
#pragma once
#include "raylib.h"
#include <string>
#include <cmath>
#include <cstdlib>

struct RackSettings {
    bool on = false;
    // feedback
    float fb = 0;          // how much of the last picture stays (0..0.98)
    float zoom = 0;        // per second: +grows into the screen, -shrinks (-1..1)
    float rot = 0;         // degrees per second (-90..90)
    float dx = 0, dy = 0;  // move per second, in screens (-0.5..0.5)
    float hue = 0;         // hue turns per second (-1..1)
    float warp = 0;        // the feedback moved by brightness (0..1)
    int blend = 0;         // 0 TRAILS (max), 1 UNDER (shows in the dark), 2 ADD, 3 DIFFERENCE
    int mirror = 0;        // 0 off, 1 left|right, 2 top|bottom, 3 four, 4 kaleido
    // time
    int time = 0;          // 0 off, 1 slit-scan down, 2 slit-scan across, 3 echo, 4 stutter, 5 shuffle
    float depth = 0.6f;    // how far back (0..1 of the 16 frames)
    // color
    int cmap = 0;          // 0 off, 1 fire, 2 ocean, 3 rainbow, 4 jet, 5 thermal, 6 toxic, 7 bone
    int chan = 0;          // 0 RGB, 1 BGR, 2 BRG, 3 GRB
    float poster = 0;      // acid posterize (0..1)
    float rainbow = 0;     // hue cycling speed (0..1)
    // beat
    bool beatZoom = false, beatFlash = false, beatNeg = false;
    int beatPreset = 0;    // 0 off, 1 every bar, 2 every 2 bars, 3 every 4 bars
};

template <class F> static void VisitRack(RackSettings& R, F&& f) {
    f.b("on", R.on); f.f("fb", R.fb); f.f("zoom", R.zoom); f.f("rot", R.rot); f.f("dx", R.dx); f.f("dy", R.dy); f.f("hue", R.hue); f.f("warp", R.warp);
    f.i("blend", R.blend); f.i("mirror", R.mirror); f.i("time", R.time); f.f("depth", R.depth); f.i("cmap", R.cmap); f.i("chan", R.chan);
    f.f("poster", R.poster); f.f("rainbow", R.rainbow); f.b("beatZoom", R.beatZoom); f.b("beatFlash", R.beatFlash); f.b("beatNeg", R.beatNeg); f.i("beatPreset", R.beatPreset);
}

struct RackPreset { const char* name; RackSettings s; };
static RackPreset MakePreset(const char* n, float fb, float zoom, float rot, float dx, float dy, float hue, float warp, int blend, int mirror, int time, float depth, int cmap, int chan, float poster, float rainbow) {
    RackSettings s; s.on = true; s.fb = fb; s.zoom = zoom; s.rot = rot; s.dx = dx; s.dy = dy; s.hue = hue; s.warp = warp; s.blend = blend; s.mirror = mirror;
    s.time = time; s.depth = depth; s.cmap = cmap; s.chan = chan; s.poster = poster; s.rainbow = rainbow;
    return { n, s };
}
static const RackPreset kRackPresets[] = {
    MakePreset("WAVES",     0.92f,  0.25f,  12, 0, 0,     0.15f, 0.25f, 0, 0, 0, 0.6f, 0, 0, 0, 0),
    MakePreset("TUNNEL",    0.95f,  0.80f,   0, 0, 0,     0.30f, 0,     1, 0, 0, 0.6f, 0, 0, 0, 0),
    MakePreset("SPIRAL",    0.93f,  0.45f,  70, 0, 0,     0.40f, 0,     0, 0, 0, 0.6f, 0, 0, 0, 0),
    MakePreset("MELT",      0.94f,  0.05f,   0, 0, -0.18f, 0.05f, 0.7f, 0, 0, 0, 0.6f, 0, 0, 0, 0),
    MakePreset("KALEIDO",   0.85f,  0.30f,  25, 0, 0,     0.25f, 0,     2, 4, 0, 0.6f, 0, 0, 0, 0),
    MakePreset("MIRRORS",   0.70f, -0.30f,   0, 0, 0,     0,     0,     0, 3, 0, 0.6f, 0, 1, 0, 0),
    MakePreset("SLIT",      0,      0,       0, 0, 0,     0,     0,     0, 0, 1, 1.0f, 0, 0, 0, 0),
    MakePreset("ECHO",      0.60f,  0,       0, 0, 0,     0.10f, 0,     3, 0, 3, 0.7f, 0, 0, 0, 0),
    MakePreset("STUTTER",   0,      0,       0, 0, 0,     0,     0,     0, 0, 4, 0.6f, 0, 2, 0, 0),
    MakePreset("SHUFFLE",   0.50f,  0,       0, 0, 0,     0,     0,     0, 1, 5, 0.8f, 4, 0, 0, 0),
    MakePreset("ACID",      0.88f,  0.15f,  -8, 0, 0,     0.60f, 0.3f,  0, 0, 0, 0.6f, 0, 3, 0.8f, 0.3f),
    MakePreset("THERMAL",   0.50f,  0.10f,   0, 0, 0,     0,     0,     1, 0, 0, 0.6f, 5, 0, 0, 0),
    MakePreset("FIRE",      0.90f,  0.08f,   0, 0, -0.10f, 0,    0.4f,  0, 0, 0, 0.6f, 1, 0, 0, 0),
    MakePreset("RAINBOW",   0.75f,  0.20f,   0, 0, 0,     0,     0,     0, 2, 0, 0.6f, 3, 0, 0, 0.5f),
};
static const int kRackPresetCount = (int)(sizeof(kRackPresets) / sizeof(kRackPresets[0]));

static const char* kRackBody = R"(
uniform sampler2D fbTex;
uniform sampler2D histTex;
uniform float pass;        // 1: time + feedback, 2: color + beat
uniform vec2 res;
uniform float fbAmt, zoomF, rotR, warp, blendM, mirrorM;
uniform vec2 shift;
uniform float hueTurn;
uniform float timeM, back, slitDepth;
uniform float cmap, chanM, poster, rainbowT, flash, negOn;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec3 hueShift(vec3 c, float t) {   // turn the color around the grey axis (YIQ)
    float a = t * 6.2831853;
    float y = dot(c, vec3(0.299, 0.587, 0.114));
    float i = dot(c, vec3(0.596, -0.274, -0.322));
    float q = dot(c, vec3(0.211, -0.523, 0.312));
    float ca = cos(a), sa = sin(a);
    float i2 = i * ca - q * sa, q2 = i * sa + q * ca;
    return vec3(y + 0.956 * i2 + 0.621 * q2, y - 0.272 * i2 - 0.647 * q2, y - 1.106 * i2 + 1.703 * q2);
}
vec2 mirrorUV(vec2 uv) {
    if (mirrorM > 0.5 && mirrorM < 1.5) uv.x = 0.5 - abs(uv.x - 0.5);
    else if (mirrorM > 1.5 && mirrorM < 2.5) uv.y = 0.5 - abs(uv.y - 0.5);
    else if (mirrorM > 2.5 && mirrorM < 3.5) uv = 0.5 - abs(uv - 0.5);
    else if (mirrorM > 3.5) {
        vec2 p = (uv - 0.5) * vec2(res.x / res.y, 1.0);
        float r = length(p), a = atan(p.y, p.x);
        float seg = 6.2831853 / 6.0;
        a = abs(mod(a, seg) - seg * 0.5);
        uv = vec2(cos(a), sin(a)) * r / vec2(res.x / res.y, 1.0) + 0.5;
    }
    return uv;
}
vec4 histFrame(float k, vec2 uv) {   // k frames ago (0..15), from the 4x4 atlas
    float i = mod(floor(back) - floor(k) + 32.0, 16.0);
    float col = mod(i, 4.0), row = floor(i / 4.0);
    return TEX(histTex, vec2((col + clamp(uv.x, 0.001, 0.999)) / 4.0, (3.0 - row + clamp(uv.y, 0.001, 0.999)) / 4.0));
}
vec3 palette(float t, vec3 a, vec3 b, vec3 c, vec3 d) { return a + b * cos(6.2831853 * (c * t + d)); }
vec3 colorMap(float t, float m) {
    if (m < 1.5) return clamp(vec3(t * 1.8, t * t * 1.5, pow(t, 4.0) * 1.3), 0.0, 1.0);                                   // fire
    if (m < 2.5) return clamp(vec3(t * t * 0.3, t * 0.85, 0.25 + t * 0.75), 0.0, 1.0);                                      // ocean
    if (m < 3.5) return palette(t + rainbowT, vec3(0.5), vec3(0.5), vec3(1.0), vec3(0.0, 0.33, 0.67));                      // rainbow
    if (m < 4.5) return clamp(vec3(1.5 - abs(4.0 * t - 3.0), 1.5 - abs(4.0 * t - 2.0), 1.5 - abs(4.0 * t - 1.0)), 0.0, 1.0); // jet
    if (m < 5.5) return clamp(palette(t * 0.85, vec3(0.5, 0.3, 0.3), vec3(0.6, 0.5, 0.5), vec3(1.0, 1.0, 0.5), vec3(0.0, 0.12, 0.25)) * smoothstep(0.0, 0.25, t + 0.05), 0.0, 1.0); // thermal
    if (m < 6.5) return palette(t, vec3(0.4, 0.6, 0.3), vec3(0.6, 0.5, 0.6), vec3(2.0, 1.0, 1.5), vec3(0.5, 0.2, 0.8));      // toxic
    return clamp(vec3(t * 0.88, t * 0.94, t * 1.02 + 0.04), 0.0, 1.0);                                                     // bone
}
void main() {
    vec2 uv = fragTexCoord;
    if (pass < 1.5) {
        vec2 suv = mirrorUV(uv);
        vec4 src = TEX(texture0, suv);
        // TIME: pictures from the last 16 frames
        if (timeM > 0.5 && timeM < 1.5) src = histFrame(floor((1.0 - suv.y) * 16.0 * slitDepth), suv);
        else if (timeM > 1.5 && timeM < 2.5) src = histFrame(floor(suv.x * 16.0 * slitDepth), suv);
        else if (timeM > 2.5 && timeM < 3.5) src = vec4(max(src.rgb, histFrame(floor(15.0 * slitDepth), suv).rgb * 0.8), 1.0);
        else if (timeM > 3.5) src = histFrame(0.0, suv);   // stutter / shuffle: 'back' points at the frame to show
        // FEEDBACK: the last output, moved and turned, mixed back in
        if (fbAmt > 0.001) {
            vec2 p = (uv - 0.5) * vec2(res.x / res.y, 1.0);
            float ca = cos(rotR), sa = sin(rotR);
            p = vec2(p.x * ca - p.y * sa, p.x * sa + p.y * ca) / zoomF;
            vec2 fuv = p / vec2(res.x / res.y, 1.0) + 0.5 - shift;
            fuv += (luma(src.rgb) - 0.5) * warp * 0.04 * vec2(cos(luma(src.rgb) * 12.0), sin(luma(src.rgb) * 12.0));
            vec3 f = TEX(fbTex, fuv).rgb;
            if (fuv.x < 0.0 || fuv.x > 1.0 || fuv.y < 0.0 || fuv.y > 1.0) f = vec3(0.0);
            f = clamp(hueShift(f, hueTurn), 0.0, 1.0) * fbAmt;
            vec3 o;
            if (blendM < 0.5) o = max(src.rgb, f);
            else if (blendM < 1.5) o = mix(f, src.rgb, smoothstep(0.08, 0.25, luma(src.rgb)));
            else if (blendM < 2.5) o = src.rgb * (1.0 - fbAmt * 0.5) + f;
            else o = abs(src.rgb - f);
            src = vec4(clamp(o, 0.0, 1.0), 1.0);
        }
        OUTC = vec4(src.rgb, 1.0);
    } else {
        vec3 c = TEX(texture0, uv).rgb;
        if (chanM > 0.5 && chanM < 1.5) c = c.bgr; else if (chanM > 1.5 && chanM < 2.5) c = c.brg; else if (chanM > 2.5) c = c.grb;
        if (poster > 0.001) {   // acid: fewer levels, colors turned by their brightness
            float lv = mix(16.0, 3.0, poster);
            c = floor(c * lv + 0.5) / lv;
            c = clamp(hueShift(c, luma(c) * poster * 1.5), 0.0, 1.0);
        }
        if (cmap > 0.5) c = colorMap(luma(c), cmap);
        else if (rainbowT != 0.0) c = clamp(hueShift(c, rainbowT), 0.0, 1.0);
        c = clamp(c + flash, 0.0, 1.0);
        if (negOn > 0.5) c = 1.0 - c;
        OUTC = vec4(c, 1.0);
    }
}
)";

// beat position of the music, for the BEAT controls
struct RackBeat { bool playing = false; double beat = 0; int beatsPerBar = 4; };

struct Rack {
    RackSettings s;                  // what plays now (BEAT presets change it)
    Shader sh{};
    RenderTexture2D fbA{}, fbB{}, out{}, hist{};
    int W = 0, H = 0, histIdx = 0;
    double hueAcc = 0, rainAcc = 0, lastHist = -1;
    long lastStep = -1, lastBar = -1;
    int stutterBack = 0, presetIdx = 0;
    bool ready = false;
    void load() {
#if defined(PLATFORM_ANDROID) || defined(PLATFORM_WEB)
        std::string fs = std::string("#version 100\nprecision highp float;\nvarying vec2 fragTexCoord;\nvarying vec4 fragColor;\nuniform sampler2D texture0;\n#define TEX texture2D\n#define OUTC gl_FragColor\n") + kRackBody;
#else
        std::string fs = std::string("#version 330\nin vec2 fragTexCoord;\nin vec4 fragColor;\nout vec4 finalColor;\nuniform sampler2D texture0;\n#define TEX texture\n#define OUTC finalColor\n") + kRackBody;
#endif
        sh = LoadShaderFromMemory(nullptr, fs.c_str());
        ready = sh.id > 0;
    }
    void reset() { histIdx = 0; hueAcc = rainAcc = 0; lastHist = -1; lastStep = lastBar = -1; stutterBack = 0; clearRT(fbA); clearRT(fbB); clearRT(hist); }
    static void clearRT(RenderTexture2D& r) { if (!r.id) return; BeginTextureMode(r); ClearBackground(BLACK); EndTextureMode(); }
    void size(int w, int h) {
        if (w == W && h == H && fbA.id) return;
        for (RenderTexture2D* r : { &fbA, &fbB, &out, &hist }) if (r->id) { UnloadRenderTexture(*r); r->id = 0; }
        W = w; H = h;
        fbA = LoadRenderTexture(w, h); fbB = LoadRenderTexture(w, h); out = LoadRenderTexture(w, h);
        hist = LoadRenderTexture(std::max(4, w / 4) * 4, std::max(4, h / 4) * 4);   // 16 frames, a quarter each way
        for (RenderTexture2D* r : { &fbA, &fbB, &out, &hist }) SetTextureFilter(r->texture, TEXTURE_FILTER_BILINEAR);
        reset();
    }
    void f(const char* n, float v) { int l = GetShaderLocation(sh, n); if (l >= 0) SetShaderValue(sh, l, &v, SHADER_UNIFORM_FLOAT); }
    void v2(const char* n, float a, float b) { int l = GetShaderLocation(sh, n); float v[2] = { a, b }; if (l >= 0) SetShaderValue(sh, l, v, SHADER_UNIFORM_VEC2); }
    static void Blit(Texture2D t, int w, int h) { DrawTexturePro(t, { 0, 0, (float)t.width, -(float)t.height }, { 0, 0, (float)w, (float)h }, { 0, 0 }, 0, WHITE); }

    // `in` is the composed video (a render texture's texture); dt = seconds since the last frame.
    // The result is in out.texture (same orientation as `in`).
    Texture2D& process(Texture2D in, int w, int h, double dt, double now, const RackBeat& bt, const RackSettings& user) {
        size(w, h);
        // BEAT: a new preset every 1 / 2 / 4 bars (the user's beat options stay)
        if (user.beatPreset > 0 && bt.playing) {
            long bar = (long)std::floor(bt.beat / std::max(1, bt.beatsPerBar));
            int every = user.beatPreset == 1 ? 1 : user.beatPreset == 2 ? 2 : 4;
            if (bar != lastBar && bar % every == 0) { presetIdx = (presetIdx + 1) % kRackPresetCount; s = kRackPresets[presetIdx].s; }
            if (lastBar < 0) s = kRackPresets[presetIdx].s;
            lastBar = bar;
            s.beatZoom = user.beatZoom; s.beatFlash = user.beatFlash; s.beatNeg = user.beatNeg; s.beatPreset = user.beatPreset; s.on = true;
        } else { s = user; lastBar = -1; }
        double k = std::clamp(dt, 0.0, 0.2);
        // history: about 30 pictures a second, whatever the frame rate
        if (lastHist < 0 || now - lastHist >= 1.0 / 31) {
            lastHist = now;
            histIdx = (histIdx + 1) % 16;
            int tw = hist.texture.width / 4, th = hist.texture.height / 4;
            BeginTextureMode(hist);
            DrawTexturePro(in, { 0, 0, (float)in.width, -(float)in.height }, { (float)(histIdx % 4) * tw, (float)(histIdx / 4) * th, (float)tw, (float)th }, { 0, 0 }, 0, WHITE);
            EndTextureMode();
        }
        // stutter: the picture of the start of each 1/16 repeats; shuffle: a random recent one each 1/16
        long step = (long)std::floor(bt.beat * 4);
        if (step != lastStep) { lastStep = step; stutterBack = 0; if (s.time == 5) stutterBack = 1 + rand() % std::max(1, (int)(15 * s.depth)); }
        else if (s.time == 4) stutterBack = std::min(15, stutterBack + 1);
        float backIdx = (float)histIdx;
        if (s.time == 4 || s.time == 5) backIdx = (float)((histIdx - std::min(15, stutterBack) + 16) % 16);
        double phase = bt.beat - std::floor(bt.beat);
        float pulse = (bt.playing && s.beatZoom) ? (float)std::pow(1 - phase, 3) * 0.08f : 0;
        hueAcc += s.hue * k; rainAcc += s.rainbow * k * 0.5;
        // pass 1: time + feedback -> fbB (and that is next frame's feedback)
        BeginTextureMode(fbB);
        BeginShaderMode(sh);
        f("pass", 1); v2("res", (float)w, (float)h);
        f("fbAmt", s.fb > 0 ? (float)std::pow(s.fb, k * 30) : 0.0f);
        f("zoomF", (float)std::pow(1.0 + s.zoom * 0.08, k * 30) + pulse);
        f("rotR", (float)(s.rot * k * 3.14159265 / 180));
        v2("shift", (float)(s.dx * k), (float)(-s.dy * k));
        f("hueTurn", (float)(s.hue * k));
        f("warp", s.warp); f("blendM", (float)s.blend); f("mirrorM", (float)s.mirror);
        f("timeM", (float)s.time); f("back", backIdx); f("slitDepth", s.depth);
        SetShaderValueTexture(sh, GetShaderLocation(sh, "fbTex"), fbA.texture);
        SetShaderValueTexture(sh, GetShaderLocation(sh, "histTex"), hist.texture);
        Blit(in, w, h);
        EndShaderMode();
        EndTextureMode();
        // pass 2: color + beat -> out
        BeginTextureMode(out);
        BeginShaderMode(sh);
        f("pass", 2); v2("res", (float)w, (float)h);
        f("cmap", (float)s.cmap); f("chanM", (float)s.chan); f("poster", s.poster);
        f("rainbowT", (float)std::fmod(rainAcc, 1.0));
        f("flash", (bt.playing && s.beatFlash) ? (float)std::pow(1 - phase, 4) * 0.5f : 0.0f);
        f("negOn", (bt.playing && s.beatNeg && ((long)std::floor(bt.beat)) % 2 == 1 && phase < 0.125) ? 1.0f : 0.0f);
        Blit(fbB.texture, w, h);
        EndShaderMode();
        EndTextureMode();
        std::swap(fbA, fbB);
        return out.texture;
    }
};
