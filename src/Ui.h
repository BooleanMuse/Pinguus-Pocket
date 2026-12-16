// Ui.h — immediate-mode UI on raylib, in the look of the original Pinguus:
// raylib's pixel font (drawn at an exact 2x so it stays crisp), square
// buttons with a 1px border, the "Midnight" theme with a green accent and
// yellow values, plus 12x12 pixel-art icons (Icons.h).
//
// Layers: 0 = main window, 1 = modal dialog, 2 = popup menu. Only the top-most
// open layer receives mouse/keyboard, so an open dropdown over the timeline
// never clicks the timeline too.
#pragma once
#include "raylib.h"
#include "Icons.h"
#include <string>
#include <vector>
#include <functional>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace ui {

// ---------------------------------------------------------------- theme (Pinguus "Midnight")
static const Color BG = { 12, 12, 18, 255 };
static const Color PANEL = { 24, 25, 36, 255 };
static const Color PANEL2 = { 32, 33, 47, 255 };
static const Color FIELD = { 46, 48, 64, 255 };
static const Color FIELD_HI = { 72, 74, 100, 255 };
static const Color BORDER = { 110, 112, 140, 255 };
static const Color LINE = { 44, 45, 62, 255 };
static const Color TEXT = { 245, 245, 245, 255 };
static const Color DIM = { 160, 162, 186, 255 };
static const Color FAINT = { 96, 98, 124, 255 };
static const Color ACCENT = { 120, 230, 140, 255 };   // green, like the original
static const Color VALUE = { 255, 222, 90, 255 };     // yellow numbers
static const Color ROSE = { 255, 110, 170, 255 };     // BPM / time
static const Color ACCENT2 = { 110, 200, 255, 255 };  // cyan
static const Color DANGER = { 255, 95, 95, 255 };
static const Color OK = { 120, 230, 140, 255 };
static const Color INK = { 16, 16, 22, 255 };         // text on bright buttons

// The 12 note colors of the original Pinguus keyboard (C .. B)
static const Color kNoteColors[12] = {
    { 235, 90, 90, 255 }, { 240, 150, 80, 255 }, { 235, 215, 80, 255 }, { 175, 225, 80, 255 },
    { 90, 215, 100, 255 }, { 70, 205, 160, 255 }, { 80, 205, 225, 255 }, { 90, 150, 235, 255 },
    { 110, 110, 235, 255 }, { 165, 100, 235, 255 }, { 220, 95, 220, 255 }, { 235, 90, 160, 255 } };
static Color NoteColor(int n) { return kNoteColors[((n % 12) + 12) % 12]; }

// ---------------------------------------------------------------- text
// Pixel font sizes: 20 = normal (2x), 30 = big (3x), 40 = huge (4x).
static float TextW(const std::string& s, float size = 20) { return MeasureTextEx(GetFontDefault(), s.c_str(), size, size / 10).x; }
static void Text(float x, float y, const std::string& s, float size = 20, Color c = TEXT) {
    DrawTextEx(GetFontDefault(), s.c_str(), { std::floor(x), std::floor(y) }, size, size / 10, c);
}
static void TextCenter(Rectangle r, const std::string& s, float size = 20, Color c = TEXT) {
    Text(r.x + (r.width - TextW(s, size)) / 2, r.y + (r.height - size) / 2, s, size, c);
}
static std::string Ellipsis(const std::string& s, float maxW, float size = 20) {
    if (TextW(s, size) <= maxW) return s;
    std::string t = s;
    while (!t.empty() && TextW(t + "..", size) > maxW) {
        t.pop_back();
        while (!t.empty() && ((unsigned char)t.back() & 0xC0) == 0x80) t.pop_back();   // keep UTF-8 whole
    }
    return t + "..";
}
static std::string Upper(std::string s) { for (auto& c : s) c = (char)toupper((unsigned char)c); return s; }

// ---------------------------------------------------------------- input state
static int layer = 0, inputLayer = 0;
static bool modalOpen = false;
static Vector2 mouse;
static bool pressed = false, released = false, down = false, rpressed = false, dbl = false;
static float wheel = 0;
static const void* active = nullptr;       // widget being dragged
static float activeStart = 0;
static double activeVal = 0;
static std::string* textEdit = nullptr;    // text field with focus
static bool editedThisFrame = false;
static Rectangle clipR = { -1e6f, -1e6f, 2e6f, 2e6f };
static double lastClick = 0;
static Vector2 lastClickPos;
static std::string tip;
static Vector2 tipPos;
static double hoverStart = 0;
static const void* hoverWho = nullptr;
static int cursor = MOUSE_CURSOR_DEFAULT, lastCursor = MOUSE_CURSOR_DEFAULT;

struct PopupItem { std::string label; int icon = -1; bool disabled = false; };
struct Popup {
    bool open = false;
    Rectangle r{};
    std::vector<PopupItem> items;
    std::function<void(int)> pick;
    bool fresh = false;   // opened this frame: the click that opened it must not also close it
};
static Popup popup;

struct ToastMsg { std::string s; Color c; double until; };
static std::vector<ToastMsg> toasts;
static void Toast(const std::string& s, Color c = TEXT, double secs = 3.5) {
    if (!toasts.empty() && toasts.back().s == s) { toasts.back().until = GetTime() + secs; return; }
    toasts.push_back({ s, c, GetTime() + secs });
    if (toasts.size() > 5) toasts.erase(toasts.begin());
}

// Self tests drive the mouse through this (the real mouse is ignored while on)
struct FakeMouse { bool on = false; Vector2 pos{}; bool down = false, prevDown = false, rclick = false; float wheel = 0; };
static FakeMouse fake;

static void BeginFrame() {
    mouse = GetMousePosition();
    pressed = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    released = IsMouseButtonReleased(MOUSE_BUTTON_LEFT);
    down = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
    rpressed = IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);
    wheel = GetMouseWheelMove();
    if (fake.on) {
        mouse = fake.pos; down = fake.down;
        pressed = down && !fake.prevDown; released = !down && fake.prevDown; fake.prevDown = down;
        rpressed = fake.rclick; fake.rclick = false;
        wheel = fake.wheel; fake.wheel = 0;
    }
    dbl = false;
    if (pressed) {
        double t = GetTime();
        if (t - lastClick < 0.35 && std::fabs(mouse.x - lastClickPos.x) < 4 && std::fabs(mouse.y - lastClickPos.y) < 4) dbl = true;
        lastClick = dbl ? 0 : t;
        lastClickPos = mouse;
    }
    inputLayer = popup.open ? 2 : modalOpen ? 1 : 0;
    layer = 0;
    editedThisFrame = false;
    tip.clear();
    if (!down && active) active = nullptr;
    clipR = { -1e6f, -1e6f, 2e6f, 2e6f };
    cursor = MOUSE_CURSOR_DEFAULT;
}

static bool Interactive() { return layer == inputLayer; }
static bool In(Rectangle r) { return CheckCollisionPointRec(mouse, r) && CheckCollisionPointRec(mouse, clipR); }
static bool Hover(Rectangle r) { return Interactive() && active == nullptr && In(r); }
static bool Clicked(Rectangle r) { return Hover(r) && pressed; }
static bool TypingText() { return textEdit != nullptr; }
static void Edited() { editedThisFrame = true; }

static void Tip(Rectangle r, const char* t, const void* who) {
    if (!t || !*t) return;
    if (!Hover(r)) { if (hoverWho == who) hoverWho = nullptr; return; }
    if (hoverWho != who) { hoverWho = who; hoverStart = GetTime(); }
    if (GetTime() - hoverStart > 0.45) { tip = t; tipPos = mouse; }
}

// ---------------------------------------------------------------- drawing
static void Box(Rectangle r, Color c, float = 0) { DrawRectangleRec({ std::floor(r.x), std::floor(r.y), std::floor(r.width), std::floor(r.height) }, c); }
static void BoxLine(Rectangle r, Color c, float = 0, float th = 1) { DrawRectangleLinesEx({ std::floor(r.x), std::floor(r.y), std::floor(r.width), std::floor(r.height) }, th, c); }
static Color Alpha(Color c, float a) { c.a = (unsigned char)(c.a * a); return c; }
static Color Mix(Color a, Color b, float k) {
    return Color{ (unsigned char)(a.r + (b.r - a.r) * k), (unsigned char)(a.g + (b.g - a.g) * k), (unsigned char)(a.b + (b.b - a.b) * k), (unsigned char)(a.a + (b.a - a.a) * k) };
}
static void Title(float x, float y, const std::string& s, Color c = ACCENT) { Text(x, y, Upper(s), 20, c); }

// ---------------------------------------------------------------- buttons
// Button with optional icon. on = latched (drawn in the accent color).
static bool Button(Rectangle r, const std::string& label, bool on = false, bool enabled = true, Color accent = ACCENT, int icon = -1, const char* tipText = nullptr) {
    bool h = enabled && Hover(r);
    Color bg = on ? accent : (h ? FIELD_HI : FIELD);
    Box(r, enabled ? bg : Alpha(FIELD, 0.45f));
    BoxLine(r, on ? Mix(accent, WHITE, 0.4f) : (enabled ? BORDER : Alpha(BORDER, 0.35f)));
    Color tc = on ? INK : (enabled ? TEXT : FAINT);
    if (icon >= 0 && label.empty()) DrawIconCentered(icon, r, 2, tc);
    else if (icon >= 0) {
        float lw = TextW(label);
        float total = 24 + 8 + lw;
        if (total > r.width - 12) { std::string l = Ellipsis(label, r.width - 44); lw = TextW(l); total = 32 + lw; DrawIcon(icon, r.x + (r.width - total) / 2, r.y + (r.height - 24) / 2, 2, tc); Text(r.x + (r.width - total) / 2 + 32, r.y + (r.height - 20) / 2, l, 20, tc); }
        else { DrawIcon(icon, r.x + (r.width - total) / 2, r.y + (r.height - 24) / 2, 2, tc); Text(r.x + (r.width - total) / 2 + 32, r.y + (r.height - 20) / 2, label, 20, tc); }
    } else TextCenter(r, Ellipsis(label, r.width - 10), 20, tc);
    if (tipText) Tip(r, tipText, tipText);
    return h && pressed;
}
static bool IconButton(Rectangle r, int icon, bool on = false, const char* tipText = nullptr, bool enabled = true, Color accent = ACCENT) {
    return Button(r, "", on, enabled, accent, icon, tipText);
}

static bool Check(Rectangle r, const std::string& label, bool* v, const char* tipText = nullptr) {
    bool h = Hover(r);
    Rectangle b = { r.x, r.y + (r.height - 20) / 2, 20, 20 };
    Box(b, h ? FIELD_HI : FIELD);
    BoxLine(b, *v ? ACCENT : BORDER);
    if (*v) Box({ b.x + 4, b.y + 4, 12, 12 }, ACCENT);
    Text(r.x + 30, r.y + (r.height - 20) / 2, Ellipsis(label, r.width - 30), 20, *v ? TEXT : DIM);
    if (tipText) Tip(r, tipText, v);
    if (h && pressed) { *v = !*v; Edited(); return true; }
    return false;
}

// Slider: drag; Ctrl = fine; right click = default value. Filled bar like the
// original MASTER volume meter.
static bool Slider(Rectangle r, const std::string& label, float* v, float mn, float mx, const char* fmt = "%.2f", float def = NAN, const char* tipText = nullptr, const void* id = nullptr) {
    bool changed = false;
    if (!id) id = v;
    if (Hover(r) && pressed) active = id;
    if (Hover(r) && rpressed && !std::isnan(def)) { *v = def; changed = true; }
    if (active == id && down && Interactive()) {
        float k = std::clamp((mouse.x - r.x) / r.width, 0.0f, 1.0f);
        float nv = mn + (mx - mn) * k;
        if (IsKeyDown(KEY_LEFT_CONTROL)) nv = *v + (GetMouseDelta().x / r.width) * (mx - mn) * 0.1f;
        nv = std::clamp(nv, mn, mx);
        if (nv != *v) { *v = nv; changed = true; }
    }
    bool h = Hover(r) || active == id;
    if (h) cursor = MOUSE_CURSOR_RESIZE_EW;
    Box(r, FIELD);
    float k = (mx > mn) ? std::clamp((*v - mn) / (mx - mn), 0.0f, 1.0f) : 0;
    Color fill = Alpha(ACCENT, h ? 0.7f : 0.5f);
    if (mn < 0 && mx > 0) {
        float z = (0 - mn) / (mx - mn);
        float a = std::min(z, k), b = std::max(z, k);
        Box({ r.x + r.width * a, r.y + 1, r.width * (b - a), r.height - 2 }, fill);
    } else Box({ r.x + 1, r.y + 1, std::max(0.0f, r.width * k - 2), r.height - 2 }, fill);
    BoxLine(r, h ? TEXT : BORDER);
    char buf[64]; snprintf(buf, sizeof(buf), fmt, *v);
    Text(r.x + 8, r.y + (r.height - 20) / 2, Ellipsis(label, r.width - TextW(buf) - 24), 20, TEXT);
    Text(r.x + r.width - 8 - TextW(buf), r.y + (r.height - 20) / 2, buf, 20, VALUE);
    if (tipText) Tip(r, tipText, id);
    if (changed) Edited();
    return changed;
}

// Slider over a 0..1 position with custom value text (e.g. a log frequency).
// `id` must be stable across frames (point it at the real field).
static bool SliderK(Rectangle r, const std::string& label, const void* id, float* k, const std::string& shown, float defK = NAN, const char* tipText = nullptr) {
    bool changed = false;
    if (Hover(r) && pressed) active = id;
    if (Hover(r) && rpressed && !std::isnan(defK)) { *k = defK; changed = true; }
    if (active == id && down && Interactive()) {
        float nk = std::clamp((mouse.x - r.x) / r.width, 0.0f, 1.0f);
        if (nk != *k) { *k = nk; changed = true; }
    }
    bool h = Hover(r) || active == id;
    if (h) cursor = MOUSE_CURSOR_RESIZE_EW;
    Box(r, FIELD);
    Box({ r.x + 1, r.y + 1, std::max(0.0f, r.width * std::clamp(*k, 0.0f, 1.0f) - 2), r.height - 2 }, Alpha(ACCENT2, h ? 0.6f : 0.4f));
    BoxLine(r, h ? TEXT : BORDER);
    Text(r.x + 8, r.y + (r.height - 20) / 2, Ellipsis(label, r.width - TextW(shown) - 24), 20, TEXT);
    Text(r.x + r.width - 8 - TextW(shown), r.y + (r.height - 20) / 2, shown, 20, VALUE);
    if (tipText) Tip(r, tipText, id);
    if (changed) Edited();
    return changed;
}

// Draggable number. `step` = units per pixel; Ctrl = fine, Shift = coarse.
static bool DragNum(Rectangle r, const std::string& label, double* v, double step, double mn, double mx, const char* fmt = "%.3f", const char* tipText = nullptr) {
    bool changed = false;
    if (Hover(r) && pressed) { active = v; activeStart = mouse.x; activeVal = *v; }
    if (active == v && down && Interactive()) {
        double sc = IsKeyDown(KEY_LEFT_CONTROL) ? 0.1 : IsKeyDown(KEY_LEFT_SHIFT) ? 10 : 1;
        double nv = std::clamp(activeVal + (mouse.x - activeStart) * step * sc, mn, mx);
        if (nv != *v) { *v = nv; changed = true; }
    }
    bool h = Hover(r) || active == v;
    if (h) cursor = MOUSE_CURSOR_RESIZE_EW;
    Box(r, h ? FIELD_HI : FIELD);
    BoxLine(r, h ? TEXT : BORDER);
    char buf[64]; snprintf(buf, sizeof(buf), fmt, *v);
    Text(r.x + 8, r.y + (r.height - 20) / 2, Ellipsis(label, r.width - TextW(buf) - 30), 20, DIM);
    Text(r.x + r.width - 18 - TextW(buf), r.y + (r.height - 20) / 2, buf, 20, VALUE);
    // little "<>" drag hint
    float cy = r.y + r.height / 2;
    DrawTriangle({ r.x + r.width - 6, cy - 4 }, { r.x + r.width - 10, cy }, { r.x + r.width - 6, cy + 4 }, FAINT);
    if (tipText) Tip(r, tipText, v);
    if (changed) Edited();
    return changed;
}

// Integer with - and + buttons
static bool Stepper(Rectangle r, const std::string& label, int* v, int mn, int mx, const std::string& shown, const char* tipText = nullptr) {
    bool changed = false;
    float bw = r.height;
    Rectangle a = { r.x + r.width - bw * 2 - 2, r.y, bw, r.height }, b = { r.x + r.width - bw, r.y, bw, r.height };
    Box(r, FIELD);
    BoxLine(r, BORDER);
    Text(r.x + 8, r.y + (r.height - 20) / 2, Ellipsis(label, a.x - r.x - TextW(shown) - 24), 20, DIM);
    Text(a.x - 10 - TextW(shown), r.y + (r.height - 20) / 2, shown, 20, VALUE);
    if (IconButton(a, IC_MINUS) && *v > mn) { (*v)--; changed = true; }
    if (IconButton(b, IC_PLUS) && *v < mx) { (*v)++; changed = true; }
    if (tipText) Tip(r, tipText, v);
    if (changed) Edited();
    return changed;
}

static void OpenPopup(Rectangle anchor, const std::vector<PopupItem>& items, std::function<void(int)> pick) {
    popup.open = true;
    popup.fresh = true;
    popup.items = items;
    popup.pick = std::move(pick);
    float w = anchor.width;
    for (auto& s : items) w = std::max(w, TextW(s.label) + (s.icon >= 0 ? 60 : 30));
    float h = 0;
    for (auto& s : items) h += s.label == "-" ? 10 : 32;
    h += 6;
    float x = std::min(anchor.x, (float)GetScreenWidth() - w - 4);
    float y = anchor.y + anchor.height + 2;
    if (y + h > GetScreenHeight() - 4) y = std::max(4.0f, anchor.y - h - 2);
    popup.r = { x, y, w, h };
}
static void ContextMenu(const std::vector<PopupItem>& items, std::function<void(int)> pick) {
    OpenPopup({ mouse.x, mouse.y - 2, 1, 0 }, items, std::move(pick));
}
static std::vector<PopupItem> Items(const std::vector<std::string>& l) { std::vector<PopupItem> v; for (auto& s : l) v.push_back({ s }); return v; }

// Dropdown. The choice arrives in a later frame (when the menu is clicked), so
// it is stored aside and handed to the next call with the same `id`; nothing is
// ever written through a pointer that may no longer exist. If `v` is a local,
// pass a stable `id`.
static bool Choice(Rectangle r, const std::string& label, int* v, const std::vector<std::string>& opts, const void* id = nullptr, const char* tipText = nullptr) {
    static const void* pickedFor = nullptr;
    static int pickedValue = -1;
    if (!id) id = v;
    if (pickedFor == id) {
        pickedFor = nullptr;
        *v = pickedValue;
        Edited();
        return true;
    }
    bool h = Hover(r);
    Box(r, h ? FIELD_HI : FIELD);
    BoxLine(r, h ? TEXT : BORDER);
    float lw = label.empty() ? 0 : TextW(label) + 14;
    if (!label.empty()) Text(r.x + 8, r.y + (r.height - 20) / 2, label, 20, DIM);
    std::string cur = (*v >= 0 && *v < (int)opts.size()) ? opts[*v] : "-";
    Text(r.x + lw + 8, r.y + (r.height - 20) / 2, Ellipsis(cur, r.width - lw - 36), 20, VALUE);
    DrawIcon(IC_DOWN, r.x + r.width - 26, r.y + (r.height - 24) / 2, 2, DIM);
    if (tipText) Tip(r, tipText, v);
    if (h && pressed) {
        std::vector<PopupItem> it;
        for (auto& o : opts) it.push_back({ o });
        OpenPopup(r, it, [id](int i) { pickedFor = id; pickedValue = i; });
    }
    return false;
}

// Single-line text field
static bool TextField(Rectangle r, std::string* s, const char* placeholder = "") {
    bool focus = textEdit == s;
    bool changed = false;
    if (Clicked(r)) { textEdit = s; focus = true; }
    else if (focus && pressed && !In(r)) { textEdit = nullptr; focus = false; changed = true; }
    Box(r, focus ? FIELD_HI : (Hover(r) ? FIELD_HI : FIELD));
    BoxLine(r, focus ? ACCENT : BORDER);
    if (focus && Interactive()) {
        int c;
        while ((c = GetCharPressed()) > 0) {
            int sz = 0;
            const char* u = CodepointToUTF8(c, &sz);
            s->append(u, sz);
        }
        if ((IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) && !s->empty()) {
            do { s->pop_back(); } while (!s->empty() && ((unsigned char)s->back() & 0xC0) == 0x80);
        }
        if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_ESCAPE)) { textEdit = nullptr; changed = true; }
    }
    std::string shown = s->empty() && !focus ? placeholder : *s;
    float tw = TextW(shown);
    float x = r.x + 8;
    if (tw > r.width - 20) x -= tw - (r.width - 20);
    BeginScissorMode((int)r.x + 2, (int)r.y, (int)r.width - 4, (int)r.height);
    Text(x, r.y + (r.height - 20) / 2, shown, 20, s->empty() && !focus ? FAINT : TEXT);
    if (focus && fmod(GetTime(), 1.0) < 0.55) DrawRectangle((int)(x + tw + 2), (int)r.y + 6, 3, (int)r.height - 12, ACCENT);
    EndScissorMode();
    if (changed) Edited();
    return changed;
}

static void ColorSwatches(Rectangle r, Color* c, const Color* pal, int n) {
    float w = std::min(26.0f, (r.width - (n - 1) * 4) / n);
    for (int i = 0; i < n; i++) {
        Rectangle b = { r.x + i * (w + 4), r.y + (r.height - w) / 2, w, w };
        bool sel = pal[i].r == c->r && pal[i].g == c->g && pal[i].b == c->b;
        Box(b, pal[i]);
        BoxLine(sel ? Rectangle{ b.x - 3, b.y - 3, b.width + 6, b.height + 6 } : b, sel ? TEXT : Alpha(BLACK, 0.4f), 0, sel ? 2.0f : 1.0f);
        if (Clicked(b)) { *c = pal[i]; Edited(); }
    }
}

// Small "badge" (label on colored background)
static void Badge(float x, float y, const std::string& s, Color bg, Color fg = INK) {
    float w = TextW(s) + 12;
    Box({ x, y, w, 24 }, bg);
    Text(x + 6, y + 2, s, 20, fg);
}

// ---------------------------------------------------------------- end of frame
static void EndFrame() {
    if (popup.open) {
        layer = 2;
        Rectangle r = popup.r;
        DrawRectangleRec({ r.x + 4, r.y + 4, r.width, r.height }, { 0, 0, 0, 110 });
        Box(r, PANEL2);
        BoxLine(r, BORDER);
        float y = r.y + 3;
        int picked = -1;
        for (size_t i = 0; i < popup.items.size(); i++) {
            const PopupItem& it = popup.items[i];
            if (it.label == "-") { DrawRectangle((int)r.x + 6, (int)y + 4, (int)r.width - 12, 1, LINE); y += 10; continue; }
            Rectangle ir = { r.x + 3, y, r.width - 6, 32 };
            bool h = !it.disabled && CheckCollisionPointRec(mouse, ir);
            if (h) Box(ir, FIELD_HI);
            Color tc = it.disabled ? FAINT : TEXT;
            float tx = ir.x + 10;
            if (it.icon >= 0) { DrawIcon(it.icon, tx, ir.y + 4, 2, tc); tx += 34; }
            Text(tx, ir.y + 6, it.label, 20, tc);
            if (h && pressed) picked = (int)i;
            y += 32;
        }
        if (popup.fresh) popup.fresh = false;
        else if (picked >= 0) {
            popup.open = false;
            auto f = popup.pick;
            f(picked);
        } else if ((pressed || rpressed) && !CheckCollisionPointRec(mouse, r)) popup.open = false;
        else if (IsKeyPressed(KEY_ESCAPE)) popup.open = false;
    }
    if (!tip.empty() && !popup.open) {
        float w = TextW(tip) + 16;
        float x = std::min(tipPos.x + 14, (float)GetScreenWidth() - w - 4), y = tipPos.y + 22;
        if (y + 30 > GetScreenHeight()) y = tipPos.y - 36;
        Box({ x, y, w, 30 }, { 8, 8, 12, 245 });
        BoxLine({ x, y, w, 30 }, BORDER);
        Text(x + 8, y + 5, tip, 20, TEXT);
    }
    double now = GetTime();
    toasts.erase(std::remove_if(toasts.begin(), toasts.end(), [&](const ToastMsg& t) { return t.until < now; }), toasts.end());
    float y = GetScreenHeight() - 12.0f;
    for (int i = (int)toasts.size() - 1; i >= 0; i--) {
        auto& t = toasts[i];
        float w = std::min((float)GetScreenWidth() * 0.6f, TextW(t.s) + 30);
        y -= 42;
        float a = (float)std::min(1.0, (t.until - now) / 0.3);
        Rectangle r = { GetScreenWidth() - w - 14, y, w, 36 };
        Box(r, Alpha({ 30, 31, 44, 250 }, a));
        BoxLine(r, Alpha(t.c, a));
        Box({ r.x, r.y, 5, r.height }, Alpha(t.c, a));
        Text(r.x + 15, r.y + 8, Ellipsis(t.s, w - 24), 20, Alpha(TEXT, a));
    }
    if (textEdit && pressed && inputLayer != layer) textEdit = nullptr;
    if (cursor != lastCursor) { SetMouseCursor(cursor); lastCursor = cursor; }
}

} // namespace ui
