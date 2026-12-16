// Analysis.h — detectar golpes en la canción (sin MIDI) y el tono de un clip.
#pragma once
#include "Mixer.h"
#include "Midi.h"
#include <vector>
#include <cmath>
#include <algorithm>

// Filtro biquad (RBJ)
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    static Biquad make(int type, double f, double q, double sr) {   // 0 paso bajo, 1 paso alto
        Biquad b;
        double w = 2 * 3.14159265358979323846 * f / sr, c = std::cos(w), s = std::sin(w), al = s / (2 * q), a0 = 1 + al;
        if (type == 0) { b.b0 = (1 - c) / 2; b.b1 = 1 - c; b.b2 = (1 - c) / 2; }
        else { b.b0 = (1 + c) / 2; b.b1 = -(1 + c); b.b2 = (1 + c) / 2; }
        b.a1 = -2 * c; b.a2 = 1 - al;
        b.b0 /= a0; b.b1 /= a0; b.b2 /= a0; b.a1 /= a0; b.a2 /= a0;
        return b;
    }
    float run(float x) { double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return (float)y; }
};

enum Band { BAND_ALL = 0, BAND_LOW = 1, BAND_MID = 2, BAND_HIGH = 3 };
static const char* kBandNames[4] = { "Everything", "Lows (kick, bass)", "Mids (snare, voice)", "Highs (hi-hats)" };

// Devuelve notas {t, d, n=60, v} en segundos respecto al inicio del audio.
static std::vector<MidiNote> DetectOnsets(const AudioBuf& a, int band, float sens, double minGap = 0.07) {
    std::vector<MidiNote> out;
    int64_t N = a.frames;
    if (N < 4096) return out;
    std::vector<float> x((size_t)N);
    std::vector<Biquad> f;
    auto add = [&](int type, double fr) { f.push_back(Biquad::make(type, fr, 0.707, kSR)); f.push_back(Biquad::make(type, fr, 0.707, kSR)); };
    if (band == BAND_LOW) add(0, 160);
    else if (band == BAND_MID) { add(1, 250); add(0, 3500); }
    else if (band == BAND_HIGH) add(1, 6000);
    for (int64_t i = 0; i < N; i++) {
        float s = 0.5f * (a.d[i * 2] + a.d[i * 2 + 1]);
        for (auto& b : f) s = b.run(s);
        x[i] = s;
    }
    const int hop = 441, win = 1024;
    int nf = (int)((N - win) / hop);
    if (nf < 8) return out;
    std::vector<float> env(nf), odf(nf, 0.0f);
    for (int i = 0; i < nf; i++) {
        double e = 0;
        const float* p = &x[(size_t)i * hop];
        for (int j = 0; j < win; j++) e += p[j] * p[j];
        env[i] = (float)std::log10(1e-10 + e / win);
    }
    for (int i = 2; i < nf; i++) odf[i] = std::max(0.0f, env[i] - std::min(env[i - 1], env[i - 2]));
    std::vector<float> pos;
    for (float v : odf) if (v > 0) pos.push_back(v);
    std::sort(pos.begin(), pos.end());
    float ref = pos.empty() ? 1 : std::max(1e-6f, pos[(size_t)(pos.size() * 0.98)]);
    for (auto& v : odf) v /= ref;
    std::vector<float> se = env;
    std::sort(se.begin(), se.end());
    float floorE = se[(size_t)(nf * 0.1)];
    float delta = 0.08f + 0.55f * (1 - sens);
    const int W = 10;
    double last = -1e9;
    for (int i = 1; i < nf - 1; i++) {
        if (odf[i] < odf[i - 1] || odf[i] < odf[i + 1]) continue;
        float m = 0;
        int c = 0;
        for (int k = std::max(0, i - W); k <= std::min(nf - 1, i + W); k++) { m += odf[k]; c++; }
        m /= c;
        if (odf[i] < m + delta) continue;
        if (env[i] < floorE + 1) continue;
        double t = (double)i * hop / kSR;
        if (t - last < minGap) continue;
        MidiNote n; n.t = t; n.d = 0.2; n.n = 60; n.v = (int)std::min(127.0f, 50 + 77 * std::min(1.0f, odf[i]));
        out.push_back(n);
        last = t;
    }
    for (size_t i = 0; i < out.size(); i++) {
        double next = i + 1 < out.size() ? out[i + 1].t : out[i].t + 0.6;
        out[i].d = std::max(0.03, std::min(0.6, next - out[i].t));
    }
    return out;
}

// Seconds of near-silence at the start of a clip (to snap the in-point to the
// attack, so every note starts right on the beat).
static double LeadingSilence(const AudioBuf& a) {
    float peak = 0;
    for (int64_t i = 0; i < a.frames; i++) peak = std::max(peak, std::max(std::fabs(a.d[i * 2]), std::fabs(a.d[i * 2 + 1])));
    if (peak < 1e-4f) return 0;
    float th = peak * 0.12f;
    for (int64_t i = 0; i < a.frames; i++)
        if (std::fabs(a.d[i * 2]) > th || std::fabs(a.d[i * 2 + 1]) > th)
            return std::max(0.0, (double)i / kSR - 0.005);   // keep 5 ms of pre-roll
    return 0;
}

// Peak level (0..1) of a clip, used to normalize clip volumes.
static float PeakLevel(const AudioBuf& a) {
    float peak = 0;
    for (int64_t i = 0; i < a.frames * 2; i++) peak = std::max(peak, std::fabs(a.d[i]));
    return peak;
}

// Tono fundamental (YIN simplificado). Devuelve la nota MIDI o -1.
static int DetectPitch(const AudioBuf& a, double* freqOut = nullptr) {
    const int N = 4096;
    if (a.frames < N + 1) return -1;
    std::vector<float> x((size_t)a.frames);
    for (int64_t i = 0; i < a.frames; i++) x[i] = a.d[i * 2] + a.d[i * 2 + 1];
    int64_t best = 0; double bestE = -1;
    int64_t lim = std::min<int64_t>(a.frames - N, (int64_t)(kSR * 1.5));
    for (int64_t o = 0; o <= lim; o += 1024) {
        double e = 0; for (int j = 0; j < N; j += 4) e += x[o + j] * x[o + j];
        if (e > bestE) { bestE = e; best = o; }
    }
    const float* w = &x[best];
    int minLag = kSR / 1200, maxLag = std::min(N / 2, kSR / 55);
    std::vector<double> df(maxLag + 2, 0), cm(maxLag + 2, 1);
    for (int lag = 1; lag <= maxLag; lag++) {
        double s = 0;
        for (int j = 0; j < N - maxLag; j++) { double d = w[j] - w[j + lag]; s += d * d; }
        df[lag] = s;
    }
    double run = 0;
    for (int lag = 1; lag <= maxLag; lag++) { run += df[lag]; cm[lag] = run > 0 ? df[lag] * lag / run : 1; }
    int lag = -1;
    for (int l = minLag; l <= maxLag; l++) {
        if (cm[l] < 0.15) { while (l + 1 <= maxLag && cm[l + 1] < cm[l]) l++; lag = l; break; }
    }
    if (lag < 0) {
        double m = 1e9;
        for (int l = minLag; l <= maxLag; l++) if (cm[l] < m) { m = cm[l]; lag = l; }
        if (m > 0.4) return -1;
    }
    double A = cm[std::max(1, lag - 1)], B = cm[lag], C = cm[lag + 1];
    double den = A - 2 * B + C;
    double refined = lag + (den != 0 ? (A - C) / (2 * den) : 0);
    double freq = kSR / refined;
    if (freqOut) *freqOut = freq;
    return (int)std::lround(69 + 12 * std::log2(freq / 440.0));
}
