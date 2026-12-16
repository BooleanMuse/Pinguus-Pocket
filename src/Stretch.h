// Stretch.h — change pitch without changing speed, and stretch a clip to fill
// a note (WSOLA time-stretch + resampling). Offline, per (clip, pitch, length),
// cached; the mixer then plays the result at normal speed.
#pragma once
#include "Mixer.h"
#include "Transcribe.h"
#include <complex>
#include <vector>
#include <cmath>
#include <algorithm>
#include <memory>

// WSOLA: output length = factor * input length, same pitch.
static std::vector<float> Wsola(const std::vector<float>& in, int64_t inFrames, double factor) {
    const int N = 2048, Hs = N / 2, tol = 512;
    int64_t outFrames = std::max<int64_t>(1, (int64_t)std::llround(inFrames * factor));
    std::vector<float> out((size_t)(outFrames + N) * 2, 0.0f), wsum((size_t)(outFrames + N), 0.0f);
    std::vector<float> win(N);
    for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * std::cos(2 * 3.14159265f * i / N);
    auto at = [&](int64_t i, int c) -> float { return (i >= 0 && i < inFrames) ? in[(size_t)i * 2 + c] : 0.0f; };
    int64_t prevIn = 0;                      // where the previous grain was taken from
    for (int64_t o = 0; o < outFrames; o += Hs) {
        int64_t nominal = (int64_t)(o / factor);
        int64_t best = nominal;
        if (o > 0) {
            // the grain that continues the previous one most smoothly (cross-correlation)
            int64_t natural = prevIn + Hs;
            double bestC = -1e30;
            for (int64_t d = -tol; d <= tol; d += 4) {
                int64_t cand = nominal + d;
                double c = 0;
                for (int k = 0; k < N / 2; k += 8) {
                    float a = at(natural + k, 0) + at(natural + k, 1);
                    float b = at(cand + k, 0) + at(cand + k, 1);
                    c += a * b;
                }
                if (c > bestC) { bestC = c; best = cand; }
            }
        }
        for (int k = 0; k < N; k++) {
            size_t oi = (size_t)(o + k);
            out[oi * 2] += at(best + k, 0) * win[k];
            out[oi * 2 + 1] += at(best + k, 1) * win[k];
            wsum[oi] += win[k];
        }
        prevIn = best;
    }
    for (size_t i = 0; i < wsum.size(); i++) if (wsum[i] > 1e-3f) { out[i * 2] /= wsum[i]; out[i * 2 + 1] /= wsum[i]; }
    out.resize((size_t)outFrames * 2);
    return out;
}

// Pitch by `semis` and length `outSec`, from the part of `a` starting at `fromSec`.
static std::shared_ptr<AudioBuf> PitchStretch(const AudioBuf& a, double fromSec, double semis, double outSec) {
    auto r = std::make_shared<AudioBuf>();
    double rate = std::pow(2.0, semis / 12.0);
    int64_t start = std::clamp<int64_t>((int64_t)(fromSec * kSR), 0, a.frames);
    int64_t inFrames = a.frames - start;
    if (inFrames < 64 || outSec <= 0.005) { r->frames = 0; r->d.assign(4, 0.0f); return r; }
    std::vector<float> in(a.d.begin() + start * 2, a.d.begin() + (start + inFrames) * 2);
    // 1) stretch so that 2) resampling by `rate` lands on the wanted length with the new pitch
    double factor = (outSec * kSR * rate) / inFrames;
    std::vector<float> s = std::fabs(factor - 1) < 0.002 ? in : Wsola(in, inFrames, factor);
    int64_t sFrames = (int64_t)(s.size() / 2);
    int64_t outFrames = (int64_t)std::llround(outSec * kSR);
    r->frames = outFrames;
    r->d.assign((size_t)outFrames * 2 + 4, 0.0f);
    for (int64_t i = 0; i < outFrames; i++) {
        double p = i * rate;
        int64_t k = (int64_t)p;
        if (k + 1 >= sFrames) break;
        float f = (float)(p - k);
        r->d[i * 2] = s[k * 2] + (s[k * 2 + 2] - s[k * 2]) * f;
        r->d[i * 2 + 1] = s[k * 2 + 1] + (s[k * 2 + 3] - s[k * 2 + 1]) * f;
    }
    // tiny fades so cuts do not click
    int fade = (int)std::min<int64_t>(64, outFrames / 4);
    for (int i = 0; i < fade; i++) {
        float g = (float)i / fade;
        r->d[i * 2] *= g; r->d[i * 2 + 1] *= g;
        int64_t j = outFrames - 1 - i;
        r->d[j * 2] *= g; r->d[j * 2 + 1] *= g;
    }
    return r;
}

// After a pitch shift by `ratio` the voice's formants moved too (the chipmunk
// sound). Every short frame gets its spectral envelope back: the envelope it
// has now, read at f*ratio, is the one it had at f before the shift.
static void FormantFix(AudioBuf& a, double ratio) {
    if (std::fabs(ratio - 1) < 0.01 || a.frames < 1024) return;
    const int N = 2048, H = N / 4, Q = 36;
    using C = std::complex<float>;
    std::vector<float> win(N);
    for (int i = 0; i < N; i++) win[i] = std::sqrt(0.5f - 0.5f * std::cos(2 * 3.14159265f * i / N));
    int64_t n = a.frames;
    std::vector<float> out((size_t)(n + N) * 2, 0.0f);
    std::vector<C> L(N), R(N), cep(N);
    std::vector<float> logE(N / 2 + 1);
    auto ifft = [&](std::vector<C>& x) { for (auto& v : x) v = std::conj(v); tr_detail::FFT(x); for (auto& v : x) v = std::conj(v) / (float)N; };
    for (int64_t s0 = -N; s0 < n; s0 += H) {
        for (int i = 0; i < N; i++) {
            int64_t k = s0 + i;
            float l = (k >= 0 && k < n) ? a.d[k * 2] : 0.0f, r = (k >= 0 && k < n) ? a.d[k * 2 + 1] : 0.0f;
            L[i] = C(l * win[i], 0); R[i] = C(r * win[i], 0);
        }
        tr_detail::FFT(L); tr_detail::FFT(R);
        // envelope: low part of the cepstrum of the log magnitude
        for (int k = 0; k < N; k++) cep[k] = C(std::log(std::abs(L[k]) + std::abs(R[k]) + 1e-6f), 0);
        tr_detail::FFT(cep);
        for (int k = Q; k <= N - Q; k++) cep[k] = 0;
        ifft(cep);
        for (int k = 0; k <= N / 2; k++) logE[k] = cep[k].real();   // FFT then our ifft = the smoothed log magnitude
        for (int k = 1; k < N / 2; k++) {
            double src = k * ratio;
            float target;
            if (src >= N / 2 - 1) target = logE[N / 2] - 3.0f;   // above what was there: keep it quiet
            else { int i0 = (int)src; float u = (float)(src - i0); target = logE[i0] * (1 - u) + logE[i0 + 1] * u; }
            float g = std::exp(std::clamp(target - logE[k], -3.0f, 3.0f));
            L[k] *= g; R[k] *= g; L[N - k] *= g; R[N - k] *= g;
        }
        ifft(L); ifft(R);
        for (int i = 0; i < N; i++) {
            int64_t k = s0 + i;
            if (k < 0 || k >= n) continue;
            out[(size_t)k * 2] += L[i].real() * win[i];
            out[(size_t)k * 2 + 1] += R[i].real() * win[i];
        }
    }
    // sqrt-Hann in and out with 75% overlap sums to 2
    for (int64_t k = 0; k < n; k++) { a.d[k * 2] = out[(size_t)k * 2] * 0.5f; a.d[k * 2 + 1] = out[(size_t)k * 2 + 1] * 0.5f; }
}
