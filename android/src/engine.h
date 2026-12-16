// engine.h — the sound of Pinguus Pocket: 16 pads, 8 patterns (A-H) that can
// be chained into a song, live play and recording, and per-pad effects
// (filters, crush, echo, room, stutter, pan, envelope, reverse, loop).
// The same engine renders live (audio thread) and offline (export).
#pragma once
#include "../../src/Mixer.h"
#include <mutex>
#include <memory>
#include <vector>
#include <cmath>
#include <algorithm>

static const int PSR = 44100;
static const int NPAD = 48;    // 4 groups (A-D) x 12 pads, like the EP-133 K.O. II
static const int NGROUP = 4, GPADS = 12;
static const int NPAT = 8;

// How a pad plays: once to its end, while the finger is down, or on/off
enum PlayMode { PM_ONESHOT = 0, PM_HOLD = 1, PM_TOGGLE = 2, PM_LOOP = 3 };   // PM_LOOP: a tap starts the in-time loop (video + sound), a tap stops it

struct PadSound {
    std::shared_ptr<const AudioBuf> a, rev;
    double rate = 1;
    float gain = 1, pan = 0;
    bool cut = true, reverse = false, loop = false;
    int mode = PM_ONESHOT;
    float attackMs = 2, releaseMs = 30;
    float lpHz = 20000, hpHz = 20;
    int stutter = 0;          // 0 off, 1 = 1/8, 2 = 1/16, 3 = 1/32 beat: the sound restarts
    float crush = 0;          // 0..1: fewer bits and a lower sample rate
    float echo = 0;           // 0..1 feedback echo (1/8 beat... dotted)
    int echoTime = 1;         // 0 = 1/16, 1 = 1/8, 2 = dotted 1/8, 3 = 1/4
    float room = 0;           // reverb send
    // the LOOP button: video and sound repeat until tapped again, in time
    int loopLen = 2;          // 0 the clip's own length, 1 = 1/2 bar, 2 = 1 bar, 3 = 2 bars, 4 = 4 bars
    bool loopFit = true;      // stretch the clip to fill the loop (keeps the pitch); off = cut / wait
    std::shared_ptr<const AudioBuf> fit;   // the stretched sound (made by the app)
    bool mute = false, solo = false;
    // GLITCH
    float grainMs = 0;        // GRANULAR: grain size (0 = off, 10..400 ms)
    float grainDens = 0.5f;   // 0..1 = 4..80 grains a second
    float grainSpray = 0.3f;  // 0..1: how far from the play head a grain may start (up to 0.5 s)
    float grainPitch = 0;     // 0..12 semitones of random pitch per grain
    float grainRev = 0;       // 0..1: chance of a backwards grain
    float shuffle = 0;        // SLICE SHUFFLE: 0..1 chance that the next slice jumps somewhere else or repeats
    int shuffleDiv = 1;       // 0 = 1/8, 1 = 1/16, 2 = 1/32 beat
    float tapeStop = 0;       // TAPE STOP: 0..1 = up to 1.5 s of braking when it stops
    float wobble = 0;         // TAPE WOBBLE: 0..1 warped speed
    float ring = 0;           // DIGITAL: ring mod (0 off .. 1 = 40..2000 Hz)
    float dropout = 0;        // 0..1 chance of short silences
    float skip = 0;           // 0..1 CD skips (a small piece jumps back and repeats)
};

// len = 0: plays to its own end. pass: the loop pass to skip (it already sounded live)
struct Hit { int64_t pos; int64_t len; int pad; float vel; uint32_t skipPass; bool loop = false; };
static const uint32_t NOSKIP = 0xFFFFFFFFu;
struct LastHit { int64_t clock = -1, end = -1; uint32_t count = 0; int64_t period = 0; };   // period: a loop restarts every period samples

struct Engine {
    std::mutex m;
    PadSound pad[NPAD];
    std::vector<Hit> pat[NPAT];
    int bars[NPAT];
    int cur = 0, queued = -1;              // pattern playing / waiting for the loop end
    std::vector<int> chain;                // song: patterns one after another
    bool songMode = false;
    int chainPos = 0;
    double bpm = 120; int beats = 4, quant = 4;   // quant: steps per beat, 0 = off
    bool playing = false, recording = false, metro = true;
    int64_t pos = 0, clock = 0;
    uint32_t pass = 0;
    bool songEnded = false;
    // live input
    struct Live { int pad; float vel; bool down; bool loop = false; bool midi = false; };   // loop: the LOOP button; midi: it came from a MIDI pad (not sent back)
    // KO II sound: the pads' hits go out as MIDI notes (Pocket itself silent)
    struct NoteOut { int pad; float vel; bool on; int64_t at; };
    std::vector<NoteOut> noteOut;
    bool wantNotes = false, silent = false;
    void note(int p, float v, bool on, int64_t at, bool fromMidi = false) { if (wantNotes && !fromMidi && p >= 0 && noteOut.size() < 4096) noteOut.push_back({ p, v, on, at }); }
    std::vector<Live> live;
    // a held / toggled pad being recorded: where it started
    struct Open { int64_t start; uint32_t pass; bool open = false; size_t hitIndex = 0; int pat = 0; };
    Open open[NPAD];
    bool latched[NPAD] = {};               // toggle pads that are on
    bool looping[NPAD] = {};               // pads whose LOOP button is on
    int64_t loopUntil[NPAD] = {};          // a loop plays until then: the pad's other hits do not cut it
    LastHit last[NPAD];
    std::shared_ptr<AudioBuf> clickHi, clickLo;

    struct Voice {
        std::shared_ptr<const AudioBuf> a;
        double p = 0, rate = 1, start = 0;
        float g = 1; int pad = -1; int delay = 0;
        int64_t age = 0, len = -1;         // len: samples until release (-1: to its end)
        int rel = -1;                      // samples left of the release fade (-1: none yet)
        int relLen = 1320;
        int att = 88;
        bool loop = false, live = false;   // live: held by a finger (stops on release)
        int64_t stepLen = 0;               // stutter
        // GLITCH state
        uint32_t rng = 12345;
        struct Grain { double p, rate; int len, age; };
        std::vector<Grain> grains; double grainClock = 0;
        int64_t sliceLen = 0, nextSlice = 0; double sliceAt = 0;
        bool tape = false; double tapeRate = 1, wob = 0, drift = 0;
        int skipLeft = 0, skipCount = 0; double skipFrom = 0; int skipLen = 0, skipNext = 0;
        float rnd() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) / 16777216.0f; }
    };
    std::vector<Voice> voices;
    // per-pad processing state
    Biquad2 lp[NPAD], hp[NPAD];
    // the whole mix, moved by the phone: tilt = filter, shake = beat repeat (the last 1/16 loops)
    float masterLp = 20000;
    bool repeatOn = false;
    Biquad2 mlp; float mlpHz = 0;
    std::vector<float> hist, rep;   // the last 1/16 heard, and the slice that repeats
    int64_t histPos = 0, repPos = 0;
    bool repeating = false;
    std::vector<float> dl[NPAD]; size_t dlPos[NPAD] = {};
    float crushHold[NPAD][2] = {}; int crushCnt[NPAD] = {};
    double ringPh[NPAD] = {}; int dropCnt[NPAD] = {}; bool dropOn[NPAD] = {}; uint32_t dropRng = 777;
    Reverb verb;
    std::vector<float> tmp, send;

    Engine() {
        for (int i = 0; i < NPAT; i++) bars[i] = 2;
        auto click = [](double f, float g) {
            auto b = std::make_shared<AudioBuf>();
            int n = (int)(0.05 * PSR); b->frames = n; b->d.assign((size_t)n * 2 + 4, 0.0f);
            for (int i = 0; i < n; i++) { float x = g * (float)std::sin(2 * 3.14159265 * f * i / PSR) * (float)std::exp(-i / (PSR * 0.012)); b->d[i * 2] = b->d[i * 2 + 1] = x; }
            return b;
        };
        clickHi = click(1760, 0.35f); clickLo = click(1320, 0.25f);
        for (int i = 0; i < NPAD; i++) dl[i].assign((size_t)PSR * 2 * 2, 0.0f);
    }
    std::vector<Hit>& seq() { return pat[cur]; }
    int64_t beatLen() const { return (int64_t)(60.0 / bpm * PSR); }
    int64_t loopLenOf(int p) const { return beatLen() * beats * bars[p]; }
    int64_t loopLen() const { return loopLenOf(cur); }
    // samples of one turn of a pad's LOOP
    int64_t periodOf(int padI) const {
        const PadSound& s = pad[padI];
        int64_t bar = beatLen() * beats;
        switch (s.loopLen) {
        case 1: return bar / 2; case 2: return bar; case 3: return bar * 2; case 4: return bar * 4;
        default: { const AudioBuf* a = (s.reverse ? s.rev : s.a).get(); return a ? std::max<int64_t>(256, (int64_t)(a->frames / s.rate)) : bar; }
        }
    }
    bool audible(int padI) const {
        bool anySolo = false; for (auto& p : pad) anySolo |= p.solo;
        return !pad[padI].mute && (!anySolo || pad[padI].solo);
    }
    void copyFrom(Engine& o) {
        std::lock_guard<std::mutex> l(o.m);
        for (int i = 0; i < NPAD; i++) pad[i] = o.pad[i];
        for (int i = 0; i < NPAT; i++) { pat[i] = o.pat[i]; bars[i] = o.bars[i]; }
        cur = o.cur; chain = o.chain; songMode = o.songMode;
        bpm = o.bpm; beats = o.beats; quant = o.quant;
        setupFilters();
    }
    void setupFilters() {
        for (int i = 0; i < NPAD; i++) {
            if (pad[i].lpHz < 19000) lp[i].set(0, pad[i].lpHz); else lp[i].on = false;
            if (pad[i].hpHz > 25) hp[i].set(1, pad[i].hpHz); else hp[i].on = false;
        }
    }
    int64_t quantize(int64_t p) const {
        if (quant <= 0) return p;
        int64_t step = beatLen() / quant;
        return (int64_t)std::llround((double)p / step) * step;
    }

    void release(int padI, int delay) {
        for (auto& v : voices) if (v.pad == padI && v.rel < 0) { v.len = std::max<int64_t>(0, v.age + delay); }
        if (padI >= 0 && last[padI].end > clock + delay) last[padI].end = clock + delay;
        if (padI >= 0) loopUntil[padI] = std::min(loopUntil[padI], clock + delay);
    }
    // A LOOP voice, locked to the bars when the loop plays (so it is always in time)
    void spawnLoop(int padI, float vel, int delay, int64_t len, int64_t atPos) {
        const PadSound& s = pad[padI];
        int64_t P = periodOf(padI);
        std::shared_ptr<const AudioBuf> buf = (s.loopFit && s.loopLen > 0 && s.fit) ? s.fit : (s.reverse ? s.rev : s.a);
        int64_t phase = playing ? ((atPos % P) + P) % P : 0;
        for (auto& o : voices) if (o.pad == padI && o.rel < 0) { o.len = std::max<int64_t>(0, o.age + delay); o.relLen = 220; }
        last[padI].clock = clock + delay - phase; last[padI].count++; last[padI].period = P;
        last[padI].end = len > 0 ? clock + delay + len : (int64_t)4e18;
        loopUntil[padI] = last[padI].end;
        if (!buf || buf->frames < 3) return;
        Voice v;
        v.a = buf; v.pad = padI; v.delay = delay;
        v.rate = s.rate; v.g = s.gain * vel;
        v.att = 64; v.relLen = std::max(64, (int)(s.releaseMs * PSR / 1000));
        v.loop = false;            // each turn plays once, then waits for the next turn
        v.stepLen = P; v.age = phase;
        v.len = len > 0 ? phase + len : -2;
        voices.push_back(std::move(v));
    }
    void spawn(int padI, float vel, int delay, int64_t len, bool liveHeld, const std::shared_ptr<const AudioBuf>& click = nullptr) {
        Voice v;
        v.pad = padI; v.delay = delay;
        if (padI < 0) { v.a = click; v.g = 1; }
        else {
            const PadSound& s = pad[padI];
            v.a = s.reverse ? s.rev : s.a;
            if (!v.a) { last[padI].clock = clock + delay; last[padI].end = last[padI].clock + std::max<int64_t>(len, PSR / 2); last[padI].count++; return; }   // a picture-only pad
            v.rate = s.rate; v.g = s.gain * vel;
            v.att = std::max(8, (int)(s.attackMs * PSR / 1000));
            v.relLen = std::max(64, (int)(s.releaseMs * PSR / 1000));
            v.loop = s.loop || s.mode != PM_ONESHOT;
            v.len = len > 0 ? len : (s.mode == PM_ONESHOT ? -1 : -2);   // -2: until released
            v.live = liveHeld;
            if (s.stutter) v.stepLen = beatLen() / (s.stutter == 1 ? 2 : s.stutter == 2 ? 4 : 8);
            v.rng = (uint32_t)(clock * 2654435761u) ^ (uint32_t)(padI * 97 + 1);
            if (s.shuffle > 0.01f) { v.sliceLen = std::max<int64_t>(256, beatLen() / (s.shuffleDiv == 0 ? 2 : s.shuffleDiv == 1 ? 4 : 8)); v.nextSlice = v.sliceLen; }
            if (s.cut) for (auto& o : voices) if (o.pad == padI && o.rel < 0) { o.len = std::max<int64_t>(0, o.age + delay); o.relLen = 220; }
            last[padI].clock = clock + delay;
            last[padI].period = v.loop ? (int64_t)(v.a->frames / v.rate) : 0;
            double natural = v.a->frames / v.rate;
            last[padI].end = last[padI].clock + (len > 0 ? len : v.len == -2 ? (int64_t)1e12 : (int64_t)natural);
            last[padI].count++;
        }
        if (v.a && v.a->frames > 2) voices.push_back(std::move(v));
    }
    // a hit of the pattern, recorded from live play
    void recordHit(int padI, float vel, int64_t lenGuess, bool isLoop = false) {
        int64_t L = loopLen();
        Hit h; h.pad = padI; h.vel = vel; h.len = lenGuess; h.skipPass = NOSKIP; h.loop = isLoop;
        int64_t q = quantize(pos);
        if (q >= L) { q -= L; h.skipPass = pass + 1; }
        else if (q > pos) h.skipPass = pass;
        h.pos = q;
        auto& s = seq();
        auto it = s.insert(std::upper_bound(s.begin(), s.end(), h, [](const Hit& a, const Hit& b) { return a.pos < b.pos; }), h);
        if (pad[padI].mode != PM_ONESHOT || isLoop) { open[padI].open = true; open[padI].start = q; open[padI].pass = pass; open[padI].hitIndex = it - s.begin(); open[padI].pat = cur; }
    }
    void closeHit(int padI) {
        Open& o = open[padI];
        if (!o.open) return;
        o.open = false;
        if (o.pat != cur) return;
        auto& s = seq();
        int64_t L = loopLen();
        int64_t end = quantize(pos) % L;
        int64_t len = end - o.start; if (len <= 0) len += L;
        for (auto& h : s) if (h.pad == padI && h.pos == o.start) { h.len = std::min(len, L); break; }
    }
    void nextLoop() {
        pos = 0; pass++;
        for (int i = 0; i < NPAD; i++) if (open[i].open) { auto& s = seq(); for (auto& h : s) if (h.pad == i && h.pos == open[i].start) h.len = loopLen(); open[i].open = false; }
        if (songMode && !chain.empty()) {
            chainPos++;
            if (chainPos >= (int)chain.size()) { chainPos = 0; songEnded = true; }
            cur = chain[chainPos];
        } else if (queued >= 0) { cur = queued; queued = -1; }
    }

    void masterFx(float* out, int n) {
        if (masterLp < 19000) {
            if (std::fabs(masterLp - mlpHz) > 2) { mlp.set(0, masterLp); mlpHz = masterLp; }
            for (int k = 0; k < n; k++) { out[k * 2] = mlp.run(0, out[k * 2]); out[k * 2 + 1] = mlp.run(1, out[k * 2 + 1]); }
        } else mlpHz = 0;
        int64_t len = std::max<int64_t>(512, beatLen() / 4);
        if ((int64_t)hist.size() != len * 2) { hist.assign((size_t)len * 2, 0.0f); histPos = 0; }
        if (repeatOn && !repeating) {   // take the last 1/16, in order
            rep.resize((size_t)len * 2);
            for (int64_t i = 0; i < len; i++) { int64_t j = (histPos + i) % len; rep[(size_t)i * 2] = hist[(size_t)j * 2]; rep[(size_t)i * 2 + 1] = hist[(size_t)j * 2 + 1]; }
            repPos = 0; repeating = true;
        }
        if (!repeatOn) repeating = false;
        for (int k = 0; k < n; k++) {
            if (repeating && !rep.empty()) {
                int64_t rl = (int64_t)rep.size() / 2, i = repPos % rl;
                float g = (float)std::min<int64_t>(std::min<int64_t>(i, rl - 1 - i), 64) / 64.0f;   // no clicks at the joins
                out[k * 2] = rep[(size_t)i * 2] * g; out[k * 2 + 1] = rep[(size_t)i * 2 + 1] * g;
                repPos++;
            } else {
                hist[(size_t)histPos * 2] = out[k * 2]; hist[(size_t)histPos * 2 + 1] = out[k * 2 + 1];
                histPos = (histPos + 1) % len;
            }
        }
    }
    void render(float* out, int n) {
        std::lock_guard<std::mutex> l(m);
        std::fill(out, out + n * 2, 0.0f);
        int64_t L = loopLen();
        if (pos >= L) pos %= L;
        // fingers
        for (auto& t : live) {
            const PadSound& s = pad[t.pad];
            if (!t.loop && s.mode == PM_LOOP) { if (!t.down) continue; t.loop = true; }   // a LOOP pad: every tap turns its loop on / off
            if (t.loop) {
                if (looping[t.pad]) { looping[t.pad] = false; release(t.pad, 0); note(t.pad, 0, false, clock, t.midi); if (playing && recording) closeHit(t.pad); }
                else { looping[t.pad] = true; spawnLoop(t.pad, t.vel, 0, 0, pos); note(t.pad, t.vel, true, clock, t.midi); if (playing && recording) recordHit(t.pad, t.vel, 0, true); }
                continue;
            }
            if (t.down) {
                if (s.mode == PM_TOGGLE && latched[t.pad]) {   // second tap: off
                    latched[t.pad] = false; release(t.pad, 0); note(t.pad, 0, false, clock, t.midi);
                    if (playing && recording) closeHit(t.pad);
                    continue;
                }
                if (s.mode == PM_TOGGLE) latched[t.pad] = true;
                spawn(t.pad, t.vel, 0, 0, s.mode == PM_HOLD);
                note(t.pad, t.vel, true, clock, t.midi);
                if (playing && recording) recordHit(t.pad, t.vel, 0);
            } else if (s.mode == PM_HOLD) {
                release(t.pad, 0); note(t.pad, 0, false, clock, t.midi);
                if (playing && recording) closeHit(t.pad);
            } else if (s.mode != PM_TOGGLE) note(t.pad, 0, false, clock, t.midi);   // finger up: the KO II's "key" sounds stop too
        }
        live.clear();
        // the loop
        if (playing) {
            int done = 0;
            while (done < n) {
                L = loopLen();
                int64_t seg = std::min<int64_t>(n - done, L - pos);
                for (auto& h : seq()) if (h.pos >= pos && h.pos < pos + seg && h.skipPass != pass && audible(h.pad)) {
                    int64_t at = clock + done + (h.pos - pos), len = h.len > 0 ? h.len : (h.loop ? loopLen() : PSR / 5);
                    if (h.loop) { spawnLoop(h.pad, h.vel, done + (int)(h.pos - pos), h.len > 0 ? h.len : loopLen(), h.pos); note(h.pad, h.vel, true, at); note(h.pad, 0, false, at + len); }
                    else if (at >= loopUntil[h.pad]) { spawn(h.pad, h.vel, done + (int)(h.pos - pos), h.len, false); note(h.pad, h.vel, true, at); note(h.pad, 0, false, at + len); }
                }
                if (metro && recording) {
                    int64_t bl = beatLen();
                    for (int64_t b = ((pos + bl - 1) / bl) * bl; b < pos + seg; b += bl) spawn(-1, 1, done + (int)(b - pos), 0, false, (b / bl) % beats == 0 ? clickHi : clickLo);
                }
                pos += seg; done += (int)seg;
                if (pos >= L) nextLoop();
            }
        }
        // voices, pad by pad (each pad has its own effects)
        if ((int)tmp.size() < n * 2) tmp.resize(n * 2);
        if ((int)send.size() < n) send.resize(n);
        std::fill(send.begin(), send.begin() + n, 0.0f);
        for (int pi = -1; pi < NPAD; pi++) {
            bool any = false;
            std::fill(tmp.begin(), tmp.begin() + n * 2, 0.0f);
            for (auto& v : voices) if (v.pad == pi) { if (pi >= 0 && pad[pi].grainMs >= 10) mixGrains(v, pad[pi], tmp.data(), n); else mixVoice(v, tmp.data(), n, pi >= 0 ? &pad[pi] : nullptr); any = true; }
            if (!any && (pi < 0 || pad[pi].echo <= 0)) continue;
            if (pi < 0) { for (int k = 0; k < n * 2; k++) out[k] += tmp[k]; continue; }
            processPad(pi, tmp.data(), n);
            const PadSound& s = pad[pi];
            float th = (std::clamp(s.pan, -1.0f, 1.0f) + 1) * 0.78539816f, gl = std::cos(th) * 1.41421356f, gr = std::sin(th) * 1.41421356f;
            for (int k = 0; k < n; k++) {
                float l = tmp[k * 2] * gl, r = tmp[k * 2 + 1] * gr;
                out[k * 2] += l; out[k * 2 + 1] += r;
                if (s.room > 0) send[k] += (l + r) * s.room;
            }
        }
        bool anyRoom = false; for (auto& p : pad) anyRoom |= p.room > 0;
        if (anyRoom) for (int k = 0; k < n; k++) verb.run(send[k], out[k * 2], out[k * 2 + 1]);
        voices.erase(std::remove_if(voices.begin(), voices.end(), [](const Voice& v) { return v.rel == 0; }), voices.end());
        masterFx(out, n);
        if (silent) std::fill(out, out + n * 2, 0.0f);   // KO II sound: the KO II plays, Pocket only shows
        for (int k = 0; k < n * 2; k++) { float x = out[k]; out[k] = x > 0.9f ? 0.9f + 0.1f * std::tanh((x - 0.9f) * 10) : x < -0.9f ? -0.9f + 0.1f * std::tanh((x + 0.9f) * 10) : x; }
        clock += n;
    }

private:
    void mixVoice(Voice& v, float* dst, int n, const PadSound* s = nullptr) {
        const AudioBuf& a = *v.a;
        double frames = (double)a.frames;
        bool fx = s && (s->tapeStop > 0.01f || s->wobble > 0.01f || s->shuffle > 0.01f || s->skip > 0.01f);
        int tapeLen = s ? (int)(s->tapeStop * 1.5 * PSR) : 0;
        for (int k = std::max(0, v.delay); k < n; k++) {
            if (v.len >= 0 && v.age >= v.len && v.rel < 0) { v.rel = v.relLen; if (tapeLen > 256) { v.rel = v.relLen = tapeLen; v.tape = true; } }
            if (tapeLen > 256 && !v.tape && v.rel < 0 && !v.loop && v.stepLen == 0 && v.rate > 0 && (frames - v.p) / v.rate <= tapeLen * 0.5) { v.rel = v.relLen = tapeLen; v.tape = true; }   // a one-shot brakes at its end
            float env = std::min(1.0f, (float)(v.age + 1) / v.att);
            if (v.rel >= 0) {
                if (v.rel == 0) break;
                if (v.tape) { v.tapeRate = (float)v.rel / v.relLen; env *= std::min(1.0f, v.rel / 256.0f); }
                else env *= (float)v.rel / v.relLen;
                v.rel--; if (v.rel == 0) break;
            }
            double rateNow = v.rate;
            if (fx) {
                if (v.tape) rateNow *= v.tapeRate * v.tapeRate;
                if (s->wobble > 0.01f) {
                    v.wob += (0.6 + s->wobble * 4.0) / PSR;
                    if ((v.age & 1023) == 0) v.drift = v.drift * 0.9 + (v.rnd() - 0.5) * 0.1;
                    rateNow *= 1 + s->wobble * (0.05 * std::sin(6.2831853 * v.wob) + v.drift * 0.6);
                }
                if (v.sliceLen > 0 && v.age >= v.nextSlice && v.stepLen == 0) {   // SLICE SHUFFLE: the next 1/16 jumps or repeats
                    v.nextSlice += v.sliceLen;
                    if (v.rnd() < s->shuffle) {
                        double sl = v.sliceLen * v.rate;
                        if (v.rnd() < 0.4) v.p = std::max(0.0, v.p - sl);                   // repeat the last slice
                        else { int ns = std::max(1, (int)(frames / sl)); v.p = (double)(int)(v.rnd() * ns) * sl; }   // a random slice
                    }
                }
                if (s->skip > 0.01f) {   // CD skip: a small piece jumps back a few times
                    if (v.skipLeft > 0) { if (--v.skipLeft == 0 && v.skipCount > 0) { v.skipCount--; v.p = v.skipFrom; v.skipLeft = v.skipLen; } }
                    else if (--v.skipNext <= 0) {
                        v.skipNext = (int)(PSR * (0.05 + v.rnd() * 0.15));
                        if (v.rnd() < s->skip) { v.skipLen = (int)(PSR * (0.02 + v.rnd() * 0.06)); v.skipFrom = v.p; v.skipLeft = v.skipLen; v.skipCount = 1 + (int)(v.rnd() * 4); }
                    }
                }
                if (v.sliceLen > 0 || s->skip > 0.01f) {   // no clicks at the jumps
                    int64_t ds = v.sliceLen > 0 ? std::min<int64_t>(v.nextSlice - v.age, v.age % v.sliceLen) : 64;
                    int dk = v.skipLeft > 0 ? std::min(v.skipLeft, v.skipLen - v.skipLeft) : 64;
                    env *= std::min(1.0f, (float)std::min<int64_t>(ds, dk) / 48.0f);
                }
            }
            double p = v.p;
            if (v.stepLen > 0) p = std::fmod((double)v.age, (double)v.stepLen) * v.rate;   // stutter: from the start every step
            if (p >= frames - 1) {
                if (v.loop) { v.p = std::fmod(v.p, frames - 1); p = v.stepLen > 0 ? std::fmod(p, frames - 1) : v.p; }
                else if (v.stepLen > 0) { v.age++; v.p += v.rate; continue; }   // silent until the next step
                else { v.rel = 0; break; }
            }
            int64_t i = (int64_t)p; float u = (float)(p - i);
            const float* d = &a.d[i * 2];
            dst[k * 2] += (d[0] + (d[2] - d[0]) * u) * v.g * env;
            dst[k * 2 + 1] += (d[1] + (d[3] - d[1]) * u) * v.g * env;
            v.p += rateNow; v.age++;
            if (v.loop && v.stepLen == 0 && v.p >= frames - 1) v.p = std::fmod(v.p, frames - 1);
        }
        v.delay = std::max(0, v.delay - n);
    }
    // GRANULAR: a cloud of small windowed pieces around a play head that moves at the pad's speed
    void mixGrains(Voice& v, const PadSound& s, float* dst, int n) {
        const AudioBuf& a = *v.a;
        double frames = (double)a.frames;
        int glen = std::max(64, (int)(s.grainMs * PSR / 1000));
        double every = PSR / (4.0 + s.grainDens * 76.0);
        float norm = 1.0f / std::sqrt(std::max(1.0f, (float)(glen / every)));
        bool headDone = false;
        for (int k = std::max(0, v.delay); k < n; k++) {
            if (v.len >= 0 && v.age >= v.len && v.rel < 0) v.rel = v.relLen;
            float env = std::min(1.0f, (float)(v.age + 1) / v.att);
            if (v.rel >= 0) { if (v.rel == 0) break; env *= (float)v.rel / v.relLen; v.rel--; if (v.rel == 0) break; }
            headDone = !v.loop && v.p >= frames - 1;
            if (!headDone && (v.grainClock -= 1) <= 0) {
                v.grainClock += every * (0.5 + v.rnd());
                Voice::Grain g;
                g.p = std::clamp(v.p + (v.rnd() * 2 - 1) * s.grainSpray * 0.5 * PSR, 0.0, frames - 2);
                g.rate = v.rate * std::pow(2.0, (v.rnd() * 2 - 1) * s.grainPitch / 12.0);
                if (v.rnd() < s.grainRev) g.rate = -g.rate;
                g.len = glen; g.age = 0;
                if (v.grains.size() < 64) v.grains.push_back(g);
            }
            float l = 0, r = 0;
            for (auto& g : v.grains) {
                if (g.age >= g.len) continue;
                float w = 0.5f - 0.5f * std::cos(6.2831853f * g.age / g.len);
                double gp = g.p; if (gp < 0 || gp >= frames - 1) { g.age = g.len; continue; }
                int64_t i = (int64_t)gp; float u = (float)(gp - i);
                const float* d = &a.d[i * 2];
                l += (d[0] + (d[2] - d[0]) * u) * w; r += (d[1] + (d[3] - d[1]) * u) * w;
                g.p += g.rate; g.age++;
            }
            dst[k * 2] += l * norm * v.g * env; dst[k * 2 + 1] += r * norm * v.g * env;
            v.p += v.rate; v.age++;
            if (v.loop && v.p >= frames - 1) v.p = std::fmod(v.p, frames - 1);
            if (headDone && v.grains.empty()) { v.rel = 0; break; }
        }
        v.grains.erase(std::remove_if(v.grains.begin(), v.grains.end(), [](const Voice::Grain& g) { return g.age >= g.len; }), v.grains.end());
        if (headDone && v.grains.empty() && v.rel != 0) v.rel = 0;
        v.delay = std::max(0, v.delay - n);
    }
    void processPad(int pi, float* b, int n) {
        const PadSound& s = pad[pi];
        if (hp[pi].on || lp[pi].on) for (int k = 0; k < n; k++) {
            float l = b[k * 2], r = b[k * 2 + 1];
            if (hp[pi].on) { l = hp[pi].run(0, l); r = hp[pi].run(1, r); }
            if (lp[pi].on) { l = lp[pi].run(0, l); r = lp[pi].run(1, r); }
            b[k * 2] = l; b[k * 2 + 1] = r;
        }
        if (s.crush > 0.01f) {
            float levels = std::pow(2.0f, 16 - s.crush * 13);     // 16 bits down to 3
            int hold = 1 + (int)(s.crush * s.crush * 24);          // down to ~1.8 kHz
            for (int k = 0; k < n; k++) {
                if (crushCnt[pi]++ % hold == 0) { crushHold[pi][0] = std::round(b[k * 2] * levels) / levels; crushHold[pi][1] = std::round(b[k * 2 + 1] * levels) / levels; }
                b[k * 2] = crushHold[pi][0]; b[k * 2 + 1] = crushHold[pi][1];
            }
        }
        if (s.ring > 0.01f) {   // ring mod
            double f = 40.0 * std::pow(50.0, (double)s.ring), mix = 0.5 + s.ring * 0.5;
            for (int k = 0; k < n; k++) {
                float m = (float)(1 - mix + mix * std::sin(ringPh[pi])); ringPh[pi] += 6.283185307 * f / PSR; if (ringPh[pi] > 6.283185307) ringPh[pi] -= 6.283185307;
                b[k * 2] *= m; b[k * 2 + 1] *= m;
            }
        }
        if (s.dropout > 0.01f) {   // dropouts: 20 ms blocks go silent now and then
            for (int k = 0; k < n; k++) {
                if (dropCnt[pi]++ % 882 == 0) { dropRng = dropRng * 1664525u + 1013904223u; dropOn[pi] = (dropRng >> 8) / 16777216.0f < s.dropout * 0.5f; }
                int ph = dropCnt[pi] % 882; float edge = std::min(1.0f, std::min(ph, 882 - ph) / 32.0f);
                if (dropOn[pi]) { b[k * 2] *= 1 - edge; b[k * 2 + 1] *= 1 - edge; }
            }
        }
        if (s.echo > 0.01f) {
            static const double mult[4] = { 0.25, 0.5, 0.75, 1.0 };
            size_t D = std::min(dl[pi].size() / 2 - 1, (size_t)(beatLen() * mult[s.echoTime]));
            std::vector<float>& d = dl[pi];
            size_t N = d.size() / 2;
            for (int k = 0; k < n; k++) {
                size_t rp = (dlPos[pi] + N - D) % N;
                float el = d[rp * 2], er = d[rp * 2 + 1];
                d[dlPos[pi] * 2] = b[k * 2] + er * s.echo * 0.75f;   // ping-pong
                d[dlPos[pi] * 2 + 1] = b[k * 2 + 1] + el * s.echo * 0.75f;
                b[k * 2] += el * s.echo; b[k * 2 + 1] += er * s.echo;
                dlPos[pi] = (dlPos[pi] + 1) % N;
            }
        }
    }
};
