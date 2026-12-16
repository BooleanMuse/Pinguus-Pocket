// Transcribe.h — turns a mixed song into MIDI-like tracks ("channels").
//
// No MIDI? This listens to the song and writes the tracks itself:
//   drums      kick, snare, hi-hat, other percussion and subtle hits, from the
//              spectral flux of separate frequency bands;
//   pitched    bass, melody and a second (harmony) line, from a pitch
//              "salience" map (harmonic sum per MIDI note) followed with a
//              Viterbi path so lines move like real parts instead of jumping;
//   chords     the pitch classes that ring together, per beat;
//   tempo      BPM and beat phase from the autocorrelation of the onsets.
// Runs in a worker thread; `progress` goes 0..1.
#pragma once
#include "Mixer.h"
#include "Midi.h"
#include <vector>
#include <complex>
#include <atomic>
#include <cmath>
#include <algorithm>
#include <string>
#include <numeric>
#include <cstdio>

struct TranscribeOpts {
    bool kick = true, snare = true, hats = true, perc = true, subtle = false;
    bool bass = true, melody = true, harmony = true, chords = true;
    float sens = 0.5f;          // 0 = only obvious things, 1 = catch everything
    float minNote = 0.08f;      // shortest pitched note kept (s)
    bool quantize = false;      // snap starts to the beat grid
    int melLo = 55, melHi = 93;  // melody range (a singer: ~40..84)
    int quantDiv = 4;           // grid steps per beat
};
enum DetKind { DET_DRUM = 0, DET_BASS, DET_MELODY, DET_HARMONY, DET_CHORDS };
struct DetTrack { std::string name; int kind = DET_DRUM; std::vector<MidiNote> notes; };
struct TranscribeResult { std::vector<DetTrack> tracks; double bpm = 0, beatOffset = 0; };

namespace tr_detail {

static const int SR = 22050, N = 4096, HOP = 256, PLO = 28, PHI = 96, NP = PHI - PLO + 1;

static void FFT(std::vector<std::complex<float>>& a) {
    const int n = (int)a.size();
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = -2 * 3.14159265358979323846 / len;
        std::complex<float> wl((float)std::cos(ang), (float)std::sin(ang));
        for (int i = 0; i < n; i += len) {
            std::complex<float> w(1, 0);
            for (int j = 0; j < len / 2; j++) {
                std::complex<float> u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v; a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

static float Percentile(std::vector<float> v, float q) {
    if (v.empty()) return 0;
    size_t k = (size_t)(std::clamp(q, 0.0f, 1.0f) * (v.size() - 1));
    std::nth_element(v.begin(), v.begin() + k, v.end());
    return v[k];
}

static void Normalize(std::vector<float>& c) {
    std::vector<float> pos;
    for (float v : c) if (v > 0) pos.push_back(v);
    float ref = std::max(1e-6f, Percentile(pos, 0.98f));
    for (auto& v : c) v = std::min(2.0f, v / ref);
}

struct Onset { int f; float s; };

// Peak picking with an adaptive threshold (local mean + delta)
static std::vector<Onset> Pick(const std::vector<float>& c, float delta, int minGap, int W = 8) {
    std::vector<Onset> out;
    int n = (int)c.size(), last = -1000000;
    for (int i = 1; i < n - 1; i++) {
        if (c[i] < c[i - 1] || c[i] < c[i + 1]) continue;
        float m = 0; int k = 0;
        for (int j = std::max(0, i - W); j <= std::min(n - 1, i + W); j++) { m += c[j]; k++; }
        m /= k;
        if (c[i] < m + delta) continue;
        if (i - last < minGap) { if (!out.empty() && c[i] > out.back().s) { out.back() = { i, c[i] }; last = i; } continue; }
        out.push_back({ i, c[i] });
        last = i;
    }
    return out;
}

// Most likely path through pitch range [lo,hi] (indexes into NP) with a cost
// for jumping; returns the chosen pitch index per frame.
static std::vector<int> Viterbi(const std::vector<float>& S, int nf, int lo, int hi, float jump) {
    int K = hi - lo + 1;
    std::vector<float> cost(K), ncost(K);
    std::vector<int> back((size_t)nf * K);
    for (int k = 0; k < K; k++) cost[k] = -S[(size_t)0 * NP + lo + k];
    for (int f = 1; f < nf; f++) {
        // best predecessor for each state with linear jump cost: two passes (distance transform)
        std::vector<float> best(cost);
        std::vector<int> arg(K);
        for (int k = 0; k < K; k++) arg[k] = k;
        for (int k = 1; k < K; k++) if (best[k - 1] + jump < best[k]) { best[k] = best[k - 1] + jump; arg[k] = arg[k - 1]; }
        for (int k = K - 2; k >= 0; k--) if (best[k + 1] + jump < best[k]) { best[k] = best[k + 1] + jump; arg[k] = arg[k + 1]; }
        for (int k = 0; k < K; k++) {
            ncost[k] = best[k] - S[(size_t)f * NP + lo + k];
            back[(size_t)f * K + k] = arg[k];
        }
        float mn = *std::min_element(ncost.begin(), ncost.end());
        for (int k = 0; k < K; k++) cost[k] = ncost[k] - mn;
    }
    std::vector<int> path(nf);
    int k = (int)(std::min_element(cost.begin(), cost.end()) - cost.begin());
    for (int f = nf - 1; f >= 0; f--) { path[f] = lo + k; if (f > 0) k = back[(size_t)f * K + k]; }
    return path;
}

} // namespace tr_detail

static TranscribeResult Transcribe(const AudioBuf& A, const TranscribeOpts& o, std::atomic<float>* progress = nullptr) {
    using namespace tr_detail;
    TranscribeResult R;
    // ---- mono at 22050 Hz
    int64_t n2 = A.frames / 2;
    std::vector<float> x((size_t)std::max<int64_t>(0, n2));
    for (int64_t i = 0; i < n2; i++) x[i] = 0.25f * (A.d[i * 4] + A.d[i * 4 + 1] + A.d[i * 4 + 2] + A.d[i * 4 + 3]);
    int nf = (int)((int64_t)x.size() - N) / HOP;
    if (nf < 16) return R;
    const float fr = (float)SR / HOP;           // frames per second
    const float binHz = (float)SR / N;

    // ---- tables
    std::vector<float> win(N);
    for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * std::cos(2 * 3.14159265f * i / (N - 1));
    const int H = 8;
    struct Rng { int a, b; float w; };
    std::vector<Rng> harm((size_t)NP * H);
    std::vector<Rng> fund(NP);
    for (int p = 0; p < NP; p++) {
        double f0 = 440.0 * std::pow(2.0, (PLO + p - 69) / 12.0);
        for (int h = 1; h <= H; h++) {
            double c = h * f0 / binHz;
            double w = std::max(1.0, c * (std::pow(2.0, 1.0 / 24) - 1));
            Rng r{ (int)std::floor(c - w), (int)std::ceil(c + w), (float)std::pow(0.8, h - 1) };
            if (h * f0 > 5000 || r.b >= N / 2) r.w = 0;
            r.a = std::max(1, r.a); r.b = std::min(N / 2 - 1, r.b);
            harm[(size_t)p * H + h - 1] = r;
        }
        fund[p] = harm[(size_t)p * H];
    }

    // Drums use a short 1024-sample window (46 ms) centered on the same instant as
    // the long pitch window: the long one "sees" a hit as soon as it enters its
    // edge, ~150 ms too early.
    const int NS = 1024, OFF = (N - NS) / 2;
    const float binS = (float)SR / NS;
    std::vector<float> winS(NS);
    for (int i = 0; i < NS; i++) winS[i] = 0.5f - 0.5f * std::cos(2 * 3.14159265f * i / (NS - 1));
    auto bandS = [&](double lo, double hi) { return std::make_pair(std::max(1, (int)(lo / binS)), std::min(NS / 2 - 1, (int)(hi / binS))); };
    auto sLow = bandS(35, 150), sLowMid = bandS(150, 400), sMid = bandS(1500, 5000), sHigh = bandS(6000, 10500), sFull = bandS(30, 10500);
    std::vector<std::complex<float>> bufS(NS);
    std::vector<float> lmS(NS / 2), prevS(NS / 2, 0.0f);
    std::vector<float> fluxLow(nf), fluxLowMid(nf), fluxMid(nf), fluxHigh(nf), fluxFull(nf), energy(nf);
    std::vector<float> eLow(nf), eLowMid(nf), eMid(nf), eHigh(nf);   // band energies (short window) for decay tests
    std::vector<float> S((size_t)nf * NP, 0.0f);
    std::vector<std::complex<float>> buf(N);
    std::vector<float> lm(N / 2), prev(N / 2, 0.0f);
    for (int f = 0; f < nf; f++) {
        const float* s = &x[(size_t)f * HOP];
        for (int i = 0; i < N; i++) buf[i] = { s[i] * win[i], 0.0f };
        FFT(buf);
        float e = 0;
        for (int k = 0; k < N / 2; k++) { float m = std::abs(buf[k]); lm[k] = std::log1p(m); e += m * m; }
        energy[f] = std::log10(1e-9f + e);
        for (int i = 0; i < NS; i++) bufS[i] = { s[OFF + i] * winS[i], 0.0f };
        FFT(bufS);
        float el = 0, elm = 0, em = 0, eh = 0;
        for (int k = 0; k < NS / 2; k++) {
            float mg = std::abs(bufS[k]);
            lmS[k] = std::log1p(mg);
            if (k >= sLow.first && k <= sLow.second) el += mg * mg;
            if (k >= sLowMid.first && k <= sLowMid.second) elm += mg * mg;
            else if (k >= sMid.first && k <= sMid.second) em += mg * mg;
            else if (k >= sHigh.first && k <= sHigh.second) eh += mg * mg;
        }
        eLow[f] = el; eLowMid[f] = elm; eMid[f] = em; eHigh[f] = eh;
        auto flux = [&](std::pair<int, int> b) { float v = 0; for (int k = b.first; k <= b.second; k++) v += std::max(0.0f, lmS[k] - prevS[k]); return v / (b.second - b.first + 1); };
        fluxLow[f] = flux(sLow); fluxLowMid[f] = flux(sLowMid); fluxMid[f] = flux(sMid); fluxHigh[f] = flux(sHigh); fluxFull[f] = flux(sFull);
        std::swap(prevS, lmS);
        // pitch salience (harmonic sum), penalizing candidates whose fundamental is missing
        for (int p = 0; p < NP; p++) {
            float sum = 0, wsum = 0, m1 = 0;
            for (int h = 0; h < H; h++) {
                const Rng& r = harm[(size_t)p * H + h];
                if (r.w <= 0) continue;
                float mx = 0;
                for (int k = r.a; k <= r.b; k++) mx = std::max(mx, lm[k]);
                if (h == 0) m1 = mx;
                sum += r.w * mx; wsum += r.w;
            }
            float avg = wsum > 0 ? sum / wsum : 0;
            S[(size_t)f * NP + p] = sum * std::clamp(m1 / (avg + 1e-6f), 0.0f, 1.0f);
        }
        std::swap(prev, lm);
        if (progress && (f & 63) == 0) progress->store(0.8f * f / nf);
    }
    Normalize(fluxLow); Normalize(fluxLowMid); Normalize(fluxMid); Normalize(fluxHigh); Normalize(fluxFull);
#ifdef TR_DEBUG
    for (double tt : { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0 }) {
        int ff = (int)std::lround((tt - (N / 2.0) / SR + 0.008) * fr);
        float b[5] = { 0 };
        for (int k = std::max(0, ff - 2); k <= std::min(nf - 1, ff + 2); k++) { b[0] = std::max(b[0], fluxLow[k]); b[1] = std::max(b[1], fluxLowMid[k]); b[2] = std::max(b[2], fluxMid[k]); b[3] = std::max(b[3], fluxHigh[k]); b[4] = std::max(b[4], fluxFull[k]); }
        printf("t=%.2f low %.2f lowmid %.2f mid %.2f high %.2f full %.2f\n", tt, b[0], b[1], b[2], b[3], b[4]);
    }
#endif

    // ---- harmonic salience: temporal median (drops drum transients) + per-frame floor
    std::vector<float> Sh((size_t)nf * NP);
    {
        float tmp[5];
        for (int p = 0; p < NP; p++)
            for (int f = 0; f < nf; f++) {
                int k = 0;
                for (int j = f - 2; j <= f + 2; j++) tmp[k++] = S[(size_t)std::clamp(j, 0, nf - 1) * NP + p];
                std::nth_element(tmp, tmp + 2, tmp + 5);
                Sh[(size_t)f * NP + p] = tmp[2];
            }
        std::vector<float> row(NP);
        for (int f = 0; f < nf; f++) {
            for (int p = 0; p < NP; p++) row[p] = Sh[(size_t)f * NP + p];
            float floor_ = Percentile(row, 0.5f);
            for (int p = 0; p < NP; p++) Sh[(size_t)f * NP + p] = std::max(0.0f, row[p] - floor_);
        }
        float g = std::max(1e-6f, Percentile(Sh, 0.995f));
        for (auto& v : Sh) v = std::min(1.5f, v / g);
    }
    if (progress) progress->store(0.85f);

    // ---- tempo from the onset envelope
    {
        int lo = (int)(fr * 60 / 200), hi = (int)(fr * 60 / 60);
        double best = -1; int bestL = (int)(fr * 0.5);
        for (int L = lo; L <= hi && L < nf / 2; L++) {
            double r = 0;
            for (int i = 0; i + L < nf; i++) r += fluxFull[i] * fluxFull[i + L];
            r /= (nf - L);
            double bpm = 60.0 * fr / L;
            double w = std::exp(-0.5 * std::pow(std::log2(bpm / 120.0) / 0.9, 2));
            if (r * w > best) { best = r * w; bestL = L; }
        }
        R.bpm = 60.0 * fr / bestL;
        double bestPh = 0, bs = -1;
        for (int ph = 0; ph < bestL; ph++) {
            double sc = 0;
            for (int i = ph; i < nf; i += bestL) sc += fluxFull[i];
            if (sc > bs) { bs = sc; bestPh = ph; }
        }
        R.beatOffset = bestPh / fr + (N / 2.0) / SR - 0.008;
    }
    const double beat = 60.0 / R.bpm;
    const double tCenter = (N / 2.0) / SR;        // frame f is centered at f/fr + tCenter
    const double tDrum = tCenter - 0.008;          // a hit peaks just before the short window's center
    const double tPitch = 0.0;                     // pitched voicing starts when the note fills the long window
    auto quant = [&](double t) {
        if (!o.quantize) return t;
        double step = beat / std::max(1, o.quantDiv);
        return R.beatOffset + std::round((t - R.beatOffset) / step) * step;
    };

    const float d = 0.06f + 0.5f * (1 - o.sens);          // onset threshold
    auto toNotes = [&](const std::vector<Onset>& on, int pitch, double maxLen) {
        std::vector<MidiNote> v;
        for (size_t i = 0; i < on.size(); i++) {
            double t = quant(on[i].f / fr + tDrum);
            double next = i + 1 < on.size() ? on[i + 1].f / fr + tDrum : t + maxLen;
            MidiNote m; m.t = std::max(0.0, t); m.d = std::clamp(next - t, 0.03, maxLen); m.n = pitch;
            m.v = (int)std::clamp(45 + 82 * std::min(1.0f, on[i].s), 1.0f, 127.0f);
            v.push_back(m);
        }
        return v;
    };
    auto near = [&](const std::vector<Onset>& a, int f, int tol) { for (auto& x : a) if (std::abs(x.f - f) <= tol) return true; return false; };
    int gapK = (int)(0.09f * fr), gapH = (int)(0.05f * fr), tol = (int)(0.035f * fr);

    // ---- drums
    std::vector<Onset> kick, snare, hats, perc;
    // A drum hit dies away quickly; a bass or melody note starting in the same band keeps ringing.
    auto decays = [&](const std::vector<float>& e, int f, float ratio) {
        float peak = 0;
        for (int k = f; k <= std::min(nf - 1, f + (int)(0.04f * fr)); k++) peak = std::max(peak, e[k]);
        int g = std::min(nf - 1, f + (int)(0.17f * fr));
        return peak <= 0 || e[g] < ratio * peak;
    };
    if (o.kick || o.perc || o.subtle) {
        kick = Pick(fluxLow, d, gapK);
        kick.erase(std::remove_if(kick.begin(), kick.end(), [&](const Onset& k) { return !decays(eLow, k.f, 0.45f); }), kick.end());
    }
    if (o.snare || o.perc || o.subtle) {
        // snare/clap = a body (150-400 Hz) AND noise in the mids at the same moment,
        // not led by the lows (that would be a kick); hi-hats have neither
        std::vector<float> sn(nf);
        for (int f = 0; f < nf; f++) sn[f] = fluxMid[f] * std::max(fluxLowMid[f], 0.35f * fluxMid[f]) / (1.0f + fluxLow[f]);
        Normalize(sn);
        snare = Pick(sn, d, gapK);
#ifdef TR_DEBUG
        for (size_t i = 0; i < std::min<size_t>(snare.size(), 12); i++) printf("snare cand t=%.2f s=%.2f mid=%.2f lm=%.2f low=%.2f\n", snare[i].f / fr + (N / 2.0) / SR - 0.008, snare[i].s, fluxMid[snare[i].f], fluxLowMid[snare[i].f], fluxLow[snare[i].f]);
#endif
        int tolK = (int)(0.035f * fr);
        snare.erase(std::remove_if(snare.begin(), snare.end(), [&](const Onset& s) {
            if (fluxMid[s.f] < 0.3f + 0.3f * (1 - o.sens)) return true;
            // on top of a kick only a clearly strong snare counts (kick + snare together is real,
            // but a kick plus a note starting is far more common)
            for (auto& k : kick) if (std::abs(k.f - s.f) <= tolK) return fluxMid[s.f] < 1.1f * fluxLowMid[s.f];
            return false;
        }), snare.end());
    }
    if (o.hats || o.perc || o.subtle) hats = Pick(fluxHigh, d * 0.9f, gapH);
    if (o.kick) R.tracks.push_back({ "Kick", DET_DRUM, toNotes(kick, 36, 0.4) });
    if (o.snare) R.tracks.push_back({ "Snare", DET_DRUM, toNotes(snare, 38, 0.4) });
    if (o.hats) R.tracks.push_back({ "Hi-hat", DET_DRUM, toNotes(hats, 42, 0.25) });
    if (o.perc || o.subtle) {
        auto all = Pick(fluxFull, d * 0.8f, gapH);
        for (auto& on : all) if (!near(kick, on.f, tol) && !near(snare, on.f, tol) && !near(hats, on.f, tol)) perc.push_back(on);
        if (o.perc) R.tracks.push_back({ "Percussion", DET_DRUM, toNotes(perc, 39, 0.3) });
        if (o.subtle) {
            std::vector<Onset> sub;
            for (auto& on : Pick(fluxFull, d * 0.3f, gapH, 5))
                if (!near(kick, on.f, tol) && !near(snare, on.f, tol) && !near(hats, on.f, tol) && !near(perc, on.f, tol)) sub.push_back(on);
            R.tracks.push_back({ "Subtle hits", DET_DRUM, toNotes(sub, 75, 0.25) });
        }
    }
    if (progress) progress->store(0.9f);

    // ---- pitched lines
    auto line = [&](const std::vector<float>& Sx, int lo, int hi, float jump, float q, const char* name, int kind) {
        std::vector<int> path = Viterbi(Sx, nf, lo - PLO, hi - PLO, jump);
        std::vector<float> val(nf);
        for (int f = 0; f < nf; f++) val[f] = Sx[(size_t)f * NP + path[f]];
        float thr = std::max(0.08f, Percentile(val, q));
        // median-smooth the pitch
        std::vector<int> sm(path);
        for (int f = 2; f < nf - 2; f++) { int t[5] = { path[f - 2], path[f - 1], path[f], path[f + 1], path[f + 2] }; std::nth_element(t, t + 2, t + 5); sm[f] = t[2]; }
        DetTrack T{ name, kind, {} };
        int start = -1, pitch = -1; float acc = 0, peak = 0;
        bool reattack = false;
        auto close = [&](int end) {
            if (start < 0) return;
            double t0 = start / fr + tPitch, len = (end - start) / fr;
            if (len >= o.minNote) {
                MidiNote m; m.t = quant(t0); m.d = len; m.n = PLO + pitch;
                m.v = (int)std::clamp(50.0f + 77.0f * std::min(1.0f, acc / std::max(1, end - start)), 1.0f, 127.0f);
                if (!T.notes.empty() && T.notes.back().n == m.n && m.t - (T.notes.back().t + T.notes.back().d) < 0.03 && !reattack)
                    T.notes.back().d = m.t + m.d - T.notes.back().t;   // bridge a tiny dropout
                else T.notes.push_back(m);
            }
            start = -1;
        };
        for (int f = 0; f < nf; f++) {
            bool voiced = val[f] > thr;
            if (!voiced) { close(f); continue; }
            // the same pitch struck again: its salience dips and comes back
            bool again = start >= 0 && sm[f] == pitch && f >= 3 && f - start > (int)(0.08f * fr) &&
                         val[f] > 1.35f * val[f - 3] && val[f - 3] < 0.75f * peak;
            if (start >= 0 && (sm[f] != pitch || again)) { close(f); reattack = again; }
            else if (start < 0) reattack = false;
            if (start < 0) { start = f; pitch = sm[f]; acc = 0; peak = 0; }
            acc += val[f] / std::max(1e-6f, thr * 2);
            peak = std::max(peak, val[f]);
        }
        close(nf);
        R.tracks.push_back(T);
        return path;
    };
    float qv = 0.25f + 0.45f * (1 - o.sens);
    std::vector<int> bassPath, melPath;
    if (o.bass || o.harmony) { bassPath = line(Sh, 28, 52, 0.08f, qv + 0.05f, "Bass", DET_BASS); if (!o.bass) R.tracks.pop_back(); }
    if (o.melody || o.harmony || o.chords) { melPath = line(Sh, std::max(PLO + 1, o.melLo), std::min(PHI - 1, o.melHi), 0.06f, qv, "Melody", DET_MELODY); if (!o.melody) R.tracks.pop_back(); }
    if (o.harmony) {
        // second line: remove the melody (and its octaves) and the bass, then track again
        std::vector<float> S2(Sh);
        for (int f = 0; f < nf; f++)
            for (int p = 0; p < NP; p++) {
                int dm = std::abs(p - melPath[f]) % 12, db = std::abs(p - bassPath[f]) % 12;
                if (dm <= 1 || dm >= 11 || db <= 1 || db >= 11) S2[(size_t)f * NP + p] *= 0.1f;
            }
        line(S2, 48, 84, 0.07f, qv + 0.1f, "Harmony", DET_HARMONY);
    }
    if (o.chords) {
        // pitch classes ringing together, one chord per beat (or half beat when fast)
        double seg = beat >= 0.4 ? beat : beat * 2;
        DetTrack T{ "Chords", DET_CHORDS, {} };
        std::vector<int> prevPcs;
        double t = R.beatOffset;
        while (t > seg) t -= seg;
        std::vector<float> totals;
        struct Seg { double t; float chroma[12]; float total; };
        std::vector<char> drumFrame(nf, 0);
        for (auto* v : { &kick, &snare, &hats })
            for (auto& on : *v) for (int k = std::max(0, on.f - 2); k <= std::min(nf - 1, on.f + (int)(0.06f * fr)); k++) drumFrame[k] = 1;
        std::vector<Seg> segs;
        for (; t < nf / fr; t += seg) {
            Seg s{ t, {}, 0 };
            int f0 = std::max(0, (int)(t * fr)), f1 = std::min(nf, (int)((t + seg) * fr));
            for (int f = f0; f < f1; f++) {
                if (drumFrame[f]) continue;   // noise of a hit smears every pitch class
                const float* row = &Sh[(size_t)f * NP];
                for (int p = 40 - PLO; p <= 84 - PLO; p++) {
                    // only pitches that stand out from their neighbours (no semitone leakage)
                    if (row[p] < row[p - 1] || row[p] < row[p + 1]) continue;
                    int dm = std::abs(p - melPath[f]) % 12;
                    float v = row[p] * (dm == 0 ? 0.25f : 1.0f);   // the melody (any octave) is not the chord
                    s.chroma[(p + PLO) % 12] += v;
                }
            }
            for (float c : s.chroma) s.total += c;
            s.total /= std::max(1, f1 - f0);
            totals.push_back(s.total);
            segs.push_back(s);
        }
        float minTotal = Percentile(totals, 0.03f + 0.12f * (1 - o.sens));   // only skip near-silence
        // chord templates (triads + sus), smoothed over time with a Viterbi pass
        // so the chord does not flicker from beat to beat
        static const int kTpl[4][3] = { { 0, 4, 7 }, { 0, 3, 7 }, { 0, 3, 6 }, { 0, 5, 7 } };
        const int NS_ = 48 + 1;   // 48 chords + "no chord"
        int ns = (int)segs.size();
        std::vector<float> em((size_t)ns * NS_);
        for (int i = 0; i < ns; i++) {
            float sum = 0;
            for (float c : segs[i].chroma) sum += c;
            for (int st = 0; st < 48; st++) {
                int root = st / 4, ty = st % 4;
                float in = 0;
                for (int k = 0; k < 3; k++) in += segs[i].chroma[(root + kTpl[ty][k]) % 12];
                em[(size_t)i * NS_ + st] = (sum > 0 ? in / sum : 0) - (ty >= 2 ? 0.1f : 0.0f);   // prefer major / minor
            }
            em[(size_t)i * NS_ + 48] = segs[i].total > minTotal ? 0.30f - 0.1f * o.sens : 1.0f;
#ifdef TR_DEBUG
            if (i < 16) {
                int bs = 0; for (int st = 1; st < 48; st++) if (em[(size_t)i * NS_ + st] > em[(size_t)i * NS_ + bs]) bs = st;
                printf("seg %.2f best root %d type %d score %.2f total %.3f min %.3f | chroma", segs[i].t, bs / 4, bs % 4, em[(size_t)i * NS_ + bs], segs[i].total, minTotal);
                for (int k = 0; k < 12; k++) printf(" %.0f", segs[i].chroma[k]);
                printf("\n");
            }
#endif
        }
        std::vector<float> cost(NS_), nc(NS_);
        std::vector<int> back((size_t)std::max(1, ns) * NS_);
        const float change = 0.15f;
        for (int st = 0; st < NS_; st++) cost[st] = ns ? -em[st] : 0;
        for (int i = 1; i < ns; i++) {
            int bestPrev = (int)(std::min_element(cost.begin(), cost.end()) - cost.begin());
            for (int st = 0; st < NS_; st++) {
                float stay = cost[st], sw = cost[bestPrev] + change;
                if (stay <= sw) { nc[st] = stay; back[(size_t)i * NS_ + st] = st; }
                else { nc[st] = sw; back[(size_t)i * NS_ + st] = bestPrev; }
                nc[st] -= em[(size_t)i * NS_ + st];
            }
            float mn = *std::min_element(nc.begin(), nc.end());
            for (int st = 0; st < NS_; st++) cost[st] = nc[st] - mn;
        }
        std::vector<int> path(ns);
        if (ns) {
            int st = (int)(std::min_element(cost.begin(), cost.end()) - cost.begin());
            for (int i = ns - 1; i >= 0; i--) { path[i] = st; if (i > 0) st = back[(size_t)i * NS_ + st]; }
        }
        for (int i = 0; i < ns; i++) {
            auto& s = segs[i];
            std::vector<int> pcs;
            if (path[i] < 48) for (int k = 0; k < 3; k++) pcs.push_back((path[i] / 4 + kTpl[path[i] % 4][k]) % 12);
            std::sort(pcs.begin(), pcs.end());
            if (!pcs.empty() && pcs == prevPcs && !T.notes.empty()) {
                for (size_t k = T.notes.size() - pcs.size(); k < T.notes.size(); k++) T.notes[k].d = s.t + seg - T.notes[k].t;
            } else {
                for (int pc : pcs) { MidiNote m; m.t = std::max(0.0, s.t); m.d = seg; m.n = 60 + pc; m.v = 80; T.notes.push_back(m); }
            }
            prevPcs = pcs;
        }
        R.tracks.push_back(T);
    }
    for (auto& t : R.tracks) std::sort(t.notes.begin(), t.notes.end(), [](const MidiNote& a, const MidiNote& b) { return a.t < b.t || (a.t == b.t && a.n < b.n); });
    if (progress) progress->store(1.0f);
    return R;
}
