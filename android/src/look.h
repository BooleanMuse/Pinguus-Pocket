// look.h — how a pad looks in the video: where its box is, the YTPMV effects
// on every hit, color, distortion, removing a background (color key / light
// key) and shape masks. One shader does it all (GLES2 on the phone, GL3 on PC).
#pragma once
#include "raylib.h"
#include "rlgl.h"
#include <string>
#include <map>
#include <cmath>
#include <algorithm>

struct Box01 { float x = 0, y = 0, w = 1, h = 1; };

struct PadLook {
    Box01 box;                  // where in the video (0..1)
    int fit = 0;                // 0 fill (crop), 1 show all
    int idle = 2;               // not playing: 0 visible (frozen), 1 faded, 2 hidden (faded while editing)
    int vidSpeed = 1;           // 0 normal speed, 1 follows the pitch, 2 stretched over the note / loop
    float opacity = 1;
    // on every hit
    bool flipAlt = true, zoomPunch = false, flash = false, shake = false, bounce = false, squash = false;
    bool spin = false, slideIn = false, invertAlt = false, strobe = false, rgbHit = false, hueByPitch = false, glitchHit = false, fade = false;
    // color
    float bright = 1, contrast = 1, sat = 1, hue = 0, posterize = 0;
    bool gray = false, invert = false;
    // distort
    float blur = 0, pixelate = 0, rgbSplit = 0, wave = 0;
    int mirror = 0;             // 0 off, 1 left = right, 2 top = bottom, 3 four-way
    float rotate = 0, zoom = 1;
    // remove a background
    bool chroma = false; Color keyColor = { 0, 255, 0, 255 }; float keyTol = 0.18f, keySoft = 0.10f; bool spill = true;
    int lumaKey = 0; float lumaTol = 0.15f;   // 1 remove dark, 2 remove light
    // shape
    int shape = 0;              // 0 box, 1 circle, 2 polygon, 3 star, 4 heart, 5 diamond
    float sides = 6, shapeSize = 0.95f, round = 0, outline = 0, spinShape = 0;
};

static const char* kShaderBody = R"(
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec4 uvRect;
uniform vec2 texSize;
uniform vec4 cell;
uniform float flipX;
uniform float hue, sat, bright, contrast, posterize, gray, inv;
uniform float blur, pixelate, rgbSplit, glitch, seed, mirror, wave, wavePhase;
uniform float chroma, keyTol, keySoft, spill, lumaKey, lumaTol;
uniform vec3 keyColor;
uniform float shape, sides, shapeSize, shapeRot, outline, radius;
uniform vec3 outlineColor;
float h1(float x) { return fract(sin(x * 12.9898 + seed * 78.233) * 43758.5453); }
vec4 samp(vec2 uv) {
    if (blur > 0.5) {
        vec2 px = blur / texSize * 0.5;
        vec4 s = vec4(0.0); float ws = 0.0;
        for (int i = -2; i <= 2; i++) for (int j = -2; j <= 2; j++) {
            float w = 1.0 / (1.0 + float(i * i + j * j));
            s += TEX(texture0, uv + vec2(float(i), float(j)) * px) * w; ws += w;
        }
        return s / ws;
    }
    return TEX(texture0, uv);
}
vec3 hueRot(vec3 c, float a) { vec3 k = vec3(0.57735); float ca = cos(a); return c * ca + cross(k, c) * sin(a) + k * dot(k, c) * (1.0 - ca); }
vec2 cbcr(vec3 c) { return vec2(-0.1687 * c.r - 0.3313 * c.g + 0.5 * c.b, 0.5 * c.r - 0.4187 * c.g - 0.0813 * c.b); }
void main() {
    vec2 b = (gl_FragCoord.xy - cell.xy) / cell.zw;   // 0..1 in the box (y up)
    vec2 t = (fragTexCoord - uvRect.xy) / uvRect.zw;   // 0..1 in the shown part of the picture
    if (flipX > 0.5) t.x = 1.0 - t.x;
    if (mirror > 0.5) {
        if (mirror < 1.5 || mirror > 2.5) t.x = t.x < 0.5 ? t.x : 1.0 - t.x;
        if (mirror > 1.5) t.y = t.y < 0.5 ? t.y : 1.0 - t.y;
    }
    if (wave > 0.0) t.x += sin(t.y * 18.0 + wavePhase) * wave * 0.03;
    if (glitch > 0.0) { float row = floor(t.y * 24.0); if (h1(row) < glitch * 0.8) t.x += (h1(row + 7.0) - 0.5) * glitch * 0.3; }
    vec2 uv = uvRect.xy + t * uvRect.zw;
    if (pixelate > 1.0) { vec2 cs = pixelate / texSize; uv = (floor(uv / cs) + 0.5) * cs; }
    vec4 tx;
    if (rgbSplit > 0.0) { vec2 o = vec2(rgbSplit / texSize.x, 0.0); vec4 c0 = samp(uv); tx = vec4(samp(uv + o).r, c0.g, samp(uv - o).b, c0.a); }
    else tx = samp(uv);
    vec3 c = tx.rgb; float a = tx.a;
    if (chroma > 0.5) {
        float d = distance(cbcr(c), cbcr(keyColor)) * 2.0;
        float k = smoothstep(keyTol, keyTol + max(0.01, keySoft), d);
        if (spill > 0.5) { float l0 = dot(c, vec3(0.299, 0.587, 0.114)); c = mix(vec3(l0), c, 0.35 + 0.65 * k); }
        a *= k;
    }
    float l = dot(c, vec3(0.299, 0.587, 0.114));
    if (lumaKey > 0.5 && lumaKey < 1.5) a *= smoothstep(lumaTol, lumaTol + 0.08, l);
    if (lumaKey > 1.5) a *= 1.0 - smoothstep(1.0 - lumaTol - 0.08, 1.0 - lumaTol, l);
    c *= bright;
    c = (c - 0.5) * contrast + 0.5;
    l = dot(c, vec3(0.299, 0.587, 0.114));
    c = mix(vec3(l), c, sat);
    if (gray > 0.5) c = vec3(l);
    if (hue != 0.0) c = hueRot(c, hue);
    if (posterize > 1.5) c = floor(c * posterize) / (posterize - 1.0);
    if (inv > 0.5) c = 1.0 - c;
    c = clamp(c, 0.0, 1.0);
    // shape of the box
    vec2 p = (b - 0.5) * 2.0;
    p.x *= cell.z / cell.w;
    float cr = cos(shapeRot), sr = sin(shapeRot);
    p = vec2(cr * p.x - sr * p.y, sr * p.x + cr * p.y);
    float px = 2.0 / cell.w;
    float d = -1.0;
    float s = shapeSize;
    if (shape > 0.5 && shape < 1.5) d = length(p) - s;
    else if (shape > 1.5 && shape < 2.5) { float an = atan(p.x, p.y) + 3.14159265; float bn = 6.2831853 / sides; d = cos(floor(0.5 + an / bn) * bn - an) * length(p) - s * 0.9; }
    else if (shape > 2.5 && shape < 3.5) { float an = atan(p.x, p.y) + 3.14159265; float bn = 6.2831853 / sides; float f = abs(mod(an, bn) / bn - 0.5) * 2.0; d = length(p) - s * (0.45 + 0.55 * f); }
    else if (shape > 3.5 && shape < 4.5) { vec2 q = p / s; q.y = -q.y + 0.25; q.x = abs(q.x); float r = length(q - vec2(0.38, 0.32)) - 0.42; float v = (q.x + q.y * 0.85) - 0.95; d = min(r, max(v, -q.y - 0.95)) * s; }
    else if (shape > 4.5) d = (abs(p.x) + abs(p.y)) - s * 1.2;
    else if (radius > 0.0) { vec2 h = vec2(cell.z / cell.w, 1.0); vec2 q = abs(p) - (h - radius * 2.0); d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius * 2.0; }
    float inside = 1.0 - smoothstep(-px, px, d);
    if (outline > 0.0 && (shape > 0.5 || radius > 0.0)) {
        float ring = smoothstep(-outline * px - px, -outline * px, d) * inside;
        c = mix(c, outlineColor, ring); a = max(a, ring);
    }
    OUTC = vec4(c, a * inside) * colDiffuse * fragColor;
}
)";

struct LookShader {
    Shader sh{};
    std::map<std::string, int> loc;
    void load() {
#if defined(PLATFORM_ANDROID) || defined(PLATFORM_WEB)
        std::string fs = std::string("#version 100\nprecision mediump float;\nvarying vec2 fragTexCoord;\nvarying vec4 fragColor;\n#define TEX texture2D\n#define OUTC gl_FragColor\n") + kShaderBody;
#else
        std::string fs = std::string("#version 330\nin vec2 fragTexCoord;\nin vec4 fragColor;\nout vec4 finalColor;\n#define TEX texture\n#define OUTC finalColor\n") + kShaderBody;
#endif
        sh = LoadShaderFromMemory(nullptr, fs.c_str());
    }
    int at(const char* n) { auto it = loc.find(n); if (it == loc.end()) it = loc.emplace(n, GetShaderLocation(sh, n)).first; return it->second; }
    void f(const char* n, float v) { SetShaderValue(sh, at(n), &v, SHADER_UNIFORM_FLOAT); }
    void v2(const char* n, float a, float b) { float v[2] = { a, b }; SetShaderValue(sh, at(n), v, SHADER_UNIFORM_VEC2); }
    void v3(const char* n, float a, float b, float c) { float v[3] = { a, b, c }; SetShaderValue(sh, at(n), v, SHADER_UNIFORM_VEC3); }
    void v4(const char* n, float a, float b, float c, float d) { float v[4] = { a, b, c, d }; SetShaderValue(sh, at(n), v, SHADER_UNIFORM_VEC4); }
};
static LookShader g_look;

static float HashF(int i) { uint32_t x = (uint32_t)i * 374761393u + 668265263u; x = (x ^ (x >> 13)) * 1274126177u; return ((x ^ (x >> 16)) & 0xFFFFFF) / 16777216.0f; }

// What a pad shows at a moment: its texture, how long since its hit, the hit number
struct PadMoment { Texture2D tex{}; bool playing = false; double age = 1e9; uint32_t count = 0; int semis = 0; double time = 0; };

// Draws one pad's picture with its look into the box r of a W x H target
// (bound with BeginTextureMode; H is the target height for gl_FragCoord).
static bool g_lookEditing = false;   // the layout screen: hidden pads show faded (to place them)
static void DrawLook(const PadLook& L, const PadMoment& m, Rectangle r, int H, Color padColor, bool forceShow = false) {
    if (!m.tex.id || r.width < 1 || r.height < 1) return;
    if (!forceShow && L.strobe && m.playing && (m.count & 1)) return;
    float alpha = L.opacity;
    if (!m.playing && !forceShow) { if (L.idle == 2) { if (!g_lookEditing) return; alpha *= 0.3f; } else if (L.idle == 1) alpha *= 0.3f; }
    float age = (float)std::min(m.age, 10.0);
    if (m.playing && L.fade) alpha *= std::max(0.0f, 1 - age / 0.6f);
    if (alpha <= 0.003f) return;
    auto hit = [&](float tau) { return m.playing ? std::exp(-age / tau) : 0.0f; };
    // ---- the picture inside the box
    float zoom = L.zoom, dx = 0, dy = 0, rot = L.rotate, sqx = 1, sqy = 1;
    if (L.zoomPunch) zoom *= 1 + 0.2f * hit(0.09f);
    if (L.shake && m.playing) { float k = hit(0.15f) * 0.05f * std::min(r.width, r.height); int f = (int)(age * 40); dx += (HashF((int)m.count * 131 + f) - 0.5f) * 2 * k; dy += (HashF((int)m.count * 71 + f + 9) - 0.5f) * 2 * k; }
    if (L.spin) rot += 25 * hit(0.18f) * ((m.count & 1) ? -1 : 1);
    if (L.bounce && m.playing && age < 0.32f) dy -= 0.2f * r.height * std::sin(3.14159f * age / 0.32f);
    if (L.squash) { float e = hit(0.1f) * 0.3f; sqx = 1 + e; sqy = 1 - e; }
    if (L.slideIn && m.playing && age < 0.18f) { float k = 1 - age / 0.18f; dx -= r.width * k * k * ((m.count & 1) ? -1 : 1); }
    bool flip = L.flipAlt && (m.count & 1) == 0 && m.count > 0;
    float tw = (float)m.tex.width, th = (float)m.tex.height;
    float s = L.fit == 1 ? std::min(r.width / tw, r.height / th) : std::max(r.width / tw, r.height / th);
    float dw = tw * s * zoom * sqx, dh = th * s * zoom * sqy;
    float hue = (float)((L.hue + (L.hueByPitch ? m.semis * 30.0 : 0)) * DEG2RAD);
    bool inv = L.invert != (L.invertAlt && (m.count & 1));
    float bright = L.bright * (L.flash ? 1 + 1.6f * hit(0.07f) : 1.0f);
    // the box limits the picture
    BeginScissorMode((int)std::floor(r.x), (int)std::floor(r.y), (int)std::ceil(r.width + 1), (int)std::ceil(r.height + 1));
    BeginShaderMode(g_look.sh);
    g_look.v4("uvRect", 0, 0, 1, 1);
    g_look.v2("texSize", tw, th);
    g_look.v4("cell", r.x, (float)H - (r.y + r.height), r.width, r.height);
    g_look.f("flipX", flip ? 1.0f : 0.0f);
    g_look.f("hue", hue); g_look.f("sat", L.sat); g_look.f("bright", bright); g_look.f("contrast", L.contrast);
    g_look.f("posterize", L.posterize); g_look.f("gray", L.gray ? 1.0f : 0.0f); g_look.f("inv", inv ? 1.0f : 0.0f);
    g_look.f("blur", L.blur); g_look.f("pixelate", L.pixelate); g_look.f("rgbSplit", L.rgbSplit + (L.rgbHit ? 14 * hit(0.12f) : 0));
    g_look.f("glitch", L.glitchHit ? hit(0.16f) : 0.0f); g_look.f("seed", (float)(m.count % 97) + std::floor(age * 20));
    g_look.f("mirror", (float)L.mirror); g_look.f("wave", L.wave); g_look.f("wavePhase", (float)std::fmod(m.time * 6.0, 6283.0));
    g_look.f("chroma", L.chroma ? 1.0f : 0.0f); g_look.f("keyTol", L.keyTol); g_look.f("keySoft", L.keySoft); g_look.f("spill", L.spill ? 1.0f : 0.0f);
    g_look.v3("keyColor", L.keyColor.r / 255.0f, L.keyColor.g / 255.0f, L.keyColor.b / 255.0f);
    g_look.f("lumaKey", (float)L.lumaKey); g_look.f("lumaTol", L.lumaTol);
    g_look.f("shape", (float)L.shape); g_look.f("sides", std::max(3.0f, std::round(L.sides))); g_look.f("shapeSize", L.shapeSize);
    g_look.f("shapeRot", (float)(L.spinShape * m.time * DEG2RAD)); g_look.f("outline", L.outline * H / 720.0f); g_look.f("radius", L.round);
    g_look.v3("outlineColor", padColor.r / 255.0f, padColor.g / 255.0f, padColor.b / 255.0f);
    DrawTexturePro(m.tex, { 0, 0, tw, th }, { r.x + r.width / 2 + dx, r.y + r.height / 2 + dy, dw, dh }, { dw / 2, dh / 2 }, rot, Color{ 255, 255, 255, (unsigned char)(alpha * 255) });
    EndShaderMode();
    EndScissorMode();
}

// ---------------------------------------------------------------- layouts
// Ready-made places for n pads (index k of n) in a W x H video
static const char* kLayoutNames[] = { "GRID", "2 x 2", "3 x 3", "4 x 4", "BIG + SIDE", "COLUMNS", "ROWS", "STACK" };
static const int kLayouts = 8;
static Box01 LayoutBox(int layout, int k, int n, float aspect) {
    Box01 b;
    auto grid = [&](int cols, int rows) { int c = k % cols, r = (k / cols) % rows; b = { (float)c / cols, (float)r / rows, 1.0f / cols, 1.0f / rows }; };
    switch (layout) {
    default:
    case 0: {   // best grid for n in this shape
        int bc = 1; float best = 0;
        for (int c = 1; c <= n; c++) { int r = (n + c - 1) / c; float s = std::min(aspect / c, 1.0f / r * 16 / 9.0f); if (s > best) { best = s; bc = c; } }
        int rows = (n + bc - 1) / bc, row = k / bc, inRow = std::min(bc, n - row * bc);
        float cw = 1.0f / bc, x0 = (1 - inRow * cw) / 2;
        b = { x0 + (k % bc) * cw, (float)row / rows, cw, 1.0f / rows };
        break;
    }
    case 1: grid(2, 2); break;
    case 2: grid(3, 3); break;
    case 3: grid(4, 4); break;
    case 4: {
        if (k == 0) b = aspect >= 1 ? Box01{ 0, 0, 0.7f, 1 } : Box01{ 0, 0, 1, 0.65f };
        else { int m = std::max(1, n - 1); b = aspect >= 1 ? Box01{ 0.7f, (float)(k - 1) / m, 0.3f, 1.0f / m } : Box01{ (float)(k - 1) / m, 0.65f, 1.0f / m, 0.35f }; }
        break;
    }
    case 5: b = { (float)k / n, 0, 1.0f / n, 1 }; break;
    case 6: b = { 0, (float)k / n, 1, 1.0f / n }; break;
    case 7: b = { 0, 0, 1, 1 }; break;
    }
    return b;
}
