// Mixer.h — sample-accurate mixer.
//
// In a YTPMV the music IS the clips: every note is a "voice" that plays a
// slice of a clip's audio at playbackRate = 2^(semitones/12) (classic tape
// pitch), shaped by the track's attack/release and tone filters. The song is
// optional: a guide you hear while editing, part of the mix, or off, with its
// own volume and filters.
//
// The SAME code mixes in real time (miniaudio thread) and offline for the
// export, so what you hear while playing is exactly what gets exported.
// The UI thread never touches the mixer: it builds an immutable snapshot
// (ASnap) with the events already resolved and hands it over.
#pragma once
#include <vector>
#include <memory>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <cstring>

static const int kSR = 44100;

struct AudioBuf {                 // interleaved stereo at 44100 Hz
    std::vector<float> d;
    int64_t frames = 0;
};
using ABuf = std::shared_ptr<const AudioBuf>;

// Stereo biquad (RBJ). type 0 = low-pass, 1 = high-pass.
struct Biquad2 {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z[2][2] = { { 0, 0 }, { 0, 0 } };
    bool on = false;
    void set(int type, double f, double q = 0.707) {
        f = std::clamp(f, 10.0, kSR * 0.45);
        double w = 2 * 3.14159265358979323846 * f / kSR, c = std::cos(w), s = std::sin(w), al = s / (2 * q), a0 = 1 + al;
        if (type == 0) { b0 = (1 - c) / 2; b1 = 1 - c; b2 = (1 - c) / 2; }
        else { b0 = (1 + c) / 2; b1 = -(1 + c); b2 = (1 + c) / 2; }
        a1 = -2 * c; a2 = 1 - al;
        b0 /= a0; b1 /= a0; b2 /= a0; a1 /= a0; a2 /= a0;
        on = true;
    }
    // peaking EQ band: `db` of boost / cut around f
    void peak(double f, double db, double q = 1.1) {
        if (std::fabs(db) < 0.05) { on = false; return; }
        f = std::clamp(f, 10.0, kSR * 0.45);
        double A = std::pow(10.0, db / 40), w = 2 * 3.14159265358979323846 * f / kSR, c = std::cos(w), al = std::sin(w) / (2 * q);
        double a0 = 1 + al / A;
        b0 = (1 + al * A) / a0; b1 = -2 * c / a0; b2 = (1 - al * A) / a0; a1 = -2 * c / a0; a2 = (1 - al / A) / a0;
        on = true;
    }
    void reset() { z[0][0] = z[0][1] = z[1][0] = z[1][1] = 0; }
    inline float run(int ch, float x) {
        double y = b0 * x + z[ch][0];
        z[ch][0] = b1 * x - a1 * y + z[ch][1];
        z[ch][1] = b2 * x - a2 * y;
        return (float)y;
    }
};

struct AEv {
    double t, d, rate, off; float gain; int n; ABuf buf;
    double rate0 = 0, glide = 0;              // slide in from rate0 over `glide` seconds
    float vibD = 0, vibR = 0, vibDel = 0;     // vibrato: semitones, Hz, delay (s)
    float pan = 0;                            // added to the track's pan (unison voices)
    int group = -1;                           // the note it belongs to (mono only cuts other notes)
};
struct ATrack {
    std::vector<AEv> ev;
    float gain = 1, pan = 0;
    bool loop = false, mono = false, audible = true, guide = false;
    float attackMs = 2, releaseMs = 15;
    float lpHz = 20000, hpHz = 20;
    float eq[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    float room = 0;
};
static const double kEqHz[8] = { 63, 125, 250, 500, 1000, 2000, 4000, 8000 };

// Small stereo reverb (Freeverb layout: 8 combs + 4 all-passes per side)
// shared by every track; each track sends some of itself to it ("Room").
struct Reverb {
    struct Comb { std::vector<float> b; size_t i = 0; float store = 0; };
    struct AP { std::vector<float> b; size_t i = 0; };
    Comb cb[2][8]; AP ap[2][4];
    Reverb() {
        static const int cl[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 }, al[4] = { 556, 441, 341, 225 };
        for (int s = 0; s < 2; s++) {
            for (int k = 0; k < 8; k++) cb[s][k].b.assign(cl[k] + s * 23, 0.0f);
            for (int k = 0; k < 4; k++) ap[s][k].b.assign(al[k] + s * 23, 0.0f);
        }
    }
    void clear() {
        for (auto& s : cb) for (auto& c : s) { std::fill(c.b.begin(), c.b.end(), 0.0f); c.store = 0; }
        for (auto& s : ap) for (auto& a : s) std::fill(a.b.begin(), a.b.end(), 0.0f);
    }
    // in: the mono send; adds the wet stereo signal to l / r
    inline void run(float in, float& l, float& r) {
        const float fb = 0.84f, damp = 0.25f;
        float o[2];
        for (int s = 0; s < 2; s++) {
            float acc = 0;
            for (auto& c : cb[s]) {
                float y = c.b[c.i];
                c.store = y * (1 - damp) + c.store * damp;
                c.b[c.i] = in + c.store * fb;
                if (++c.i >= c.b.size()) c.i = 0;
                acc += y;
            }
            for (auto& a : ap[s]) {
                float bo = a.b[a.i];
                float y = -acc + bo;
                a.b[a.i] = acc + bo * 0.5f;
                if (++a.i >= a.b.size()) a.i = 0;
                acc = y;
            }
            o[s] = acc;
        }
        l += o[0] * 0.05f; r += o[1] * 0.05f;
    }
};
struct ASnap {
    std::vector<ATrack> tr;
    ABuf song;
    double songOff = 0;
    float songGain = 1;
    bool songMute = false;
    float songLP = 20000, songHP = 20;
    bool songVocalCut = false;
    float master = 1;
};
using SnapP = std::shared_ptr<const ASnap>;

class Mixer {
public:
    SnapP snap;
    int64_t pos = 0;

    void setSnap(SnapP s) {
        // Voices already sounding keep sounding (they hold their own buffer);
        // only the event pointers are re-placed from the current position.
        snap = std::move(s);
        setupFilters(false);
        seekPointers(false);
    }
    void reset(int64_t at, bool catchUp) {
        voices.clear();
        pos = at;
        setupFilters(true);
        seekPointers(catchUp);
    }
    // Writes n stereo frames into out (overwrites) and advances.
    void render(float* out, int n) {
        std::fill(out, out + n * 2, 0.0f);
        if (!snap) { pos += n; return; }
        const ASnap& S = *snap;
        // ---- song
        if (S.song && !S.songMute && S.songGain > 0) {
            int64_t so = (int64_t)std::llround(S.songOff * kSR);
            const AudioBuf& b = *S.song;
            for (int k = 0; k < n; k++) {
                int64_t i = pos + k - so;
                if (i < 0 || i >= b.frames) continue;
                float l = b.d[i * 2], r = b.d[i * 2 + 1];
                if (S.songVocalCut) { float s = (l - r) * 0.7f; l = s; r = -s; }
                if (songHP.on) { l = songHP.run(0, l); r = songHP.run(1, r); }
                if (songLP.on) { l = songLP.run(0, l); r = songLP.run(1, r); }
                out[k * 2] += l * S.songGain;
                out[k * 2 + 1] += r * S.songGain;
            }
        }
        // ---- new hits in this block
        for (size_t ti = 0; ti < S.tr.size(); ti++) {
            const ATrack& tr = S.tr[ti];
            size_t& p = ptr[ti];
            while (p < tr.ev.size()) {
                const AEv& e = tr.ev[p];
                int64_t s = (int64_t)std::llround(e.t * kSR);
                if (s >= pos + n) break;
                if (tr.audible) {
                    if (s < pos) spawn(tr, (int)ti, e, pos, (double)(pos - s) / kSR);
                    else spawn(tr, (int)ti, e, s, 0);
                }
                p++;
            }
        }
        // ---- voices, grouped per track so each track gets its tone filters
        if ((int)tmp.size() < n * 2) tmp.resize(n * 2);
        if ((int)send.size() < n) send.resize(n);
        std::fill(send.begin(), send.begin() + n, 0.0f);
        for (size_t ti = 0; ti <= S.tr.size(); ti++) {
            bool any = false;
            bool filtered = ti < S.tr.size() && (lp[ti].on || hp[ti].on || eqOn[ti] || S.tr[ti].room > 0);
            float* dst = filtered ? tmp.data() : out;
            if (filtered) std::fill(tmp.begin(), tmp.begin() + n * 2, 0.0f);
            for (auto& v : voices) {
                bool mine = ti < S.tr.size() ? v.track == (int)ti : (v.track < 0 || v.track >= (int)S.tr.size());
                if (!mine) continue;
                mixVoice(v, dst, n);
                any = true;
            }
            if (filtered && any) {
                for (int k = 0; k < n; k++) {
                    float l = tmp[k * 2], r = tmp[k * 2 + 1];
                    if (hp[ti].on) { l = hp[ti].run(0, l); r = hp[ti].run(1, r); }
                    if (lp[ti].on) { l = lp[ti].run(0, l); r = lp[ti].run(1, r); }
                    if (eqOn[ti]) for (int b = 0; b < 8; b++) { Biquad2& q = eq[ti * 8 + b]; if (q.on) { l = q.run(0, l); r = q.run(1, r); } }
                    out[k * 2] += l; out[k * 2 + 1] += r;
                    if (S.tr[ti].room > 0) send[k] += (l + r) * S.tr[ti].room;
                }
            }
        }
        voices.erase(std::remove_if(voices.begin(), voices.end(), [&](const Voice& v) { return v.dead || v.end <= pos + n; }), voices.end());
        // the room: runs always, so the tail keeps ringing after the notes
        if (anyRoom) for (int k = 0; k < n; k++) verb.run(send[k], out[k * 2], out[k * 2 + 1]);
        const float m = S.master;
        for (int k = 0; k < n * 2; k++) {
            float x = out[k] * m;
            // soft limiter so a fat chord does not clip
            if (x > 0.9f) x = 0.9f + 0.1f * std::tanh((x - 0.9f) * 10.0f);
            else if (x < -0.9f) x = -0.9f + 0.1f * std::tanh((x + 0.9f) * 10.0f);
            out[k] = x;
        }
        pos += n;
    }

private:
    struct Voice {
        ABuf buf;
        double p = 0, rate = 1;
        float gl = 1, gr = 1;
        int64_t start = 0, noteEnd = 0, end = 0;   // release runs from noteEnd to end
        int att = 88, rel = 661;
        bool loop = false, guide = false, dead = false;
        double phase = 0, inc = 0;
        int track = -1;
        double base = 1, rate0 = 0, glideS = 0, vibW = 0, vibDelS = 0;   // pitch moving inside the note
        float vibD = 0;
        int group = -1;
    };
    std::vector<Voice> voices;
    std::vector<size_t> ptr;
    std::vector<Biquad2> lp, hp, eq;
    std::vector<char> eqOn;
    std::vector<float> send;
    Reverb verb;
    bool anyRoom = false;
    Biquad2 songLP, songHP;
    std::vector<float> tmp;

    void setupFilters(bool resetState) {
        size_t n = snap ? snap->tr.size() : 0;
        if (lp.size() != n) { lp.assign(n, Biquad2()); hp.assign(n, Biquad2()); eq.assign(n * 8, Biquad2()); eqOn.assign(n, 0); resetState = true; }
        if (resetState) verb.clear();
        anyRoom = false;
        for (size_t i = 0; i < n; i++) {
            const ATrack& t = snap->tr[i];
            if (t.room > 0) anyRoom = true;
            eqOn[i] = 0;
            for (int b = 0; b < 8; b++) {
                Biquad2& q = eq[i * 8 + b];
                double keep[2][2]; memcpy(keep, q.z, sizeof(keep));
                q.peak(kEqHz[b], t.eq[b]);
                if (resetState) q.reset(); else memcpy(q.z, keep, sizeof(keep));
                if (q.on) eqOn[i] = 1;
            }
            if (t.lpHz < 19000) lp[i].set(0, t.lpHz); else lp[i].on = false;
            if (t.hpHz > 25) hp[i].set(1, t.hpHz); else hp[i].on = false;
            if (resetState) { lp[i].reset(); hp[i].reset(); }
        }
        if (snap && snap->songLP < 19000) songLP.set(0, snap->songLP); else songLP.on = false;
        if (snap && snap->songHP > 25) songHP.set(1, snap->songHP); else songHP.on = false;
        if (resetState) { songLP.reset(); songHP.reset(); }
    }

    void seekPointers(bool catchUp) {
        ptr.assign(snap ? snap->tr.size() : 0, 0);
        if (!snap) return;
        double t = (double)pos / kSR;
        for (size_t ti = 0; ti < snap->tr.size(); ti++) {
            const ATrack& tr = snap->tr[ti];
            size_t lo = 0, hi = tr.ev.size();
            while (lo < hi) { size_t m = (lo + hi) >> 1; if (tr.ev[m].t * kSR < pos - 0.5) lo = m + 1; else hi = m; }
            if (catchUp && tr.audible)
                for (size_t j = 0; j < lo; j++) {
                    const AEv& e = tr.ev[j];
                    if (e.t + e.d > t + 0.01) spawn(tr, (int)ti, e, pos, t - e.t);
                }
            ptr[ti] = lo;
        }
    }

    void spawn(const ATrack& tr, int ti, const AEv& e, int64_t startS, double offSec) {
        double remaining = e.d - offSec;
        if (remaining <= 0.002) return;
        Voice v;
        v.track = ti;
        v.group = e.group;
        v.start = startS;
        float th = (std::clamp(tr.pan + e.pan, -1.0f, 1.0f) + 1) * 0.78539816f;
        float g = e.gain * tr.gain;
        v.gl = std::cos(th) * 1.41421356f * g;
        v.gr = std::sin(th) * 1.41421356f * g;
        v.att = std::max(8, (int)(tr.attackMs * kSR / 1000));
        if (offSec > 0) v.att = std::max(v.att, 176);
        v.rel = std::max(16, (int)(tr.releaseMs * kSR / 1000));
        if (!e.buf) {
            if (!tr.guide) return;
            v.guide = true;
            v.inc = 440.0 * std::pow(2.0, (e.n - 69) / 12.0) / kSR;
            v.noteEnd = startS + (int64_t)(std::min(remaining, 0.6) * kSR);
            v.rel = std::max(v.rel, 400);
            v.end = v.noteEnd + v.rel;
            v.gl *= 0.2f; v.gr *= 0.2f;
        } else {
            v.buf = e.buf;
            v.rate = e.rate;
            v.base = e.rate;
            if (e.rate0 > 0 && e.glide > 0) { v.rate0 = e.rate0; v.glideS = e.glide * kSR; }
            if (e.vibD > 0) { v.vibD = e.vibD; v.vibW = 2 * 3.14159265 * e.vibR / kSR; v.vibDelS = e.vibDel * kSR; }
            v.loop = tr.loop;
            double frames = (double)e.buf->frames;
            if (frames < 2) return;
            v.p = (e.off + offSec * e.rate) * kSR;
            if (v.loop) v.p = std::fmod(v.p, frames);
            else if (v.p >= frames - 1) return;
            int64_t len = std::max<int64_t>(1, (int64_t)(remaining * kSR));
            v.noteEnd = startS + len;
            v.end = v.noteEnd + v.rel;
            if (!v.loop) {
                // the clip's own audio can run out before the note (or the release) ends
                int64_t avail = (int64_t)((frames - 1 - v.p) / v.rate);
                if (startS + avail < v.end) { v.end = startS + avail; v.noteEnd = std::min(v.noteEnd, std::max(startS, v.end - 64)); }
            }
        }
        if (tr.mono) {
            for (auto& o : voices)
                if (o.track == ti && o.start < startS && o.end > startS && (e.group < 0 || o.group != e.group)) {
                    o.noteEnd = std::min(o.noteEnd, startS);
                    o.rel = 64;
                    o.end = o.noteEnd + 64;
                }
        }
        voices.push_back(std::move(v));
    }

    void mixVoice(Voice& v, float* out, int n) {
        int64_t k0 = std::max<int64_t>(0, v.start - pos);
        int64_t k1 = std::min<int64_t>(n, v.end - pos);
        if (k0 >= k1) return;
        const AudioBuf* b = v.buf.get();
        const double frames = b ? (double)b->frames : 0;
        for (int64_t k = k0; k < k1; k++) {
            int64_t S = pos + k;
            float env = std::min(1.0f, (float)(S - v.start + 1) / v.att);
            if (S >= v.noteEnd) env *= 1.0f - (float)(S - v.noteEnd) / std::max<int64_t>(1, v.end - v.noteEnd);
            if (env <= 0) continue;
            float l, r;
            if (v.guide) {
                double ph = v.phase - std::floor(v.phase);
                float tri = (float)(ph < 0.5 ? 4 * ph - 1 : 3 - 4 * ph);
                float dec = std::exp(-(float)(S - v.start) / (kSR * 0.25f));
                l = r = tri * dec;
                v.phase += v.inc;
            } else {
                if (v.loop) { if (v.p >= frames - 1) v.p = std::fmod(v.p, frames - 1); }
                else if (v.p >= frames - 1) { v.dead = true; return; }
                if ((v.glideS > 0 || v.vibD > 0) && ((S - v.start) & 31) == 0) {
                    double el = (double)(S - v.start), r = v.base;
                    if (v.glideS > 0 && el < v.glideS) r *= std::pow(v.rate0 / v.base, 1 - el / v.glideS);
                    if (v.vibD > 0 && el > v.vibDelS) {
                        double fadeIn = std::min(1.0, (el - v.vibDelS) / (0.25 * kSR));
                        r *= std::exp2(v.vibD * fadeIn * std::sin(v.vibW * el) / 12.0);
                    }
                    v.rate = r;
                }
                int64_t i = (int64_t)v.p;
                float f = (float)(v.p - i);
                const float* d = &b->d[i * 2];
                l = d[0] + (d[2] - d[0]) * f;
                r = d[1] + (d[3] - d[1]) * f;
                v.p += v.rate;
            }
            out[k * 2] += l * v.gl * env;
            out[k * 2 + 1] += r * v.gr * env;
        }
    }
};
