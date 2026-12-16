// media_android.cpp — media.h on the phone: NDK MediaExtractor + MediaCodec
// decode clips, MediaCodec + MediaMuxer write the MP4 (H.264 + AAC).
#include "media.h"
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaMuxer.h>
#include <media/NdkMediaFormat.h>
#include <android/log.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <deque>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "PinguusPocket", __VA_ARGS__)

static int32_t I32(AMediaFormat* f, const char* k, int32_t def) { int32_t v; return AMediaFormat_getInt32(f, k, &v) ? v : def; }

struct Ex {
    AMediaExtractor* ex = nullptr;
    int fd = -1;
    bool open(const std::string& path) {
        fd = ::open(path.c_str(), O_RDONLY);
        if (fd < 0) return false;
        off_t len = lseek(fd, 0, SEEK_END);
        ex = AMediaExtractor_new();
        if (AMediaExtractor_setDataSourceFd(ex, fd, 0, len) != AMEDIA_OK) return false;
        return true;
    }
    // first track whose mime starts with `kind` ("video/" or "audio/")
    int track(const char* kind, AMediaFormat** fmtOut = nullptr, std::string* mimeOut = nullptr) {
        size_t n = AMediaExtractor_getTrackCount(ex);
        for (size_t i = 0; i < n; i++) {
            AMediaFormat* f = AMediaExtractor_getTrackFormat(ex, i);
            const char* mime = nullptr;
            AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime);
            if (mime && strncmp(mime, kind, strlen(kind)) == 0) {
                if (mimeOut) *mimeOut = mime;
                if (fmtOut) *fmtOut = f; else AMediaFormat_delete(f);
                return (int)i;
            }
            AMediaFormat_delete(f);
        }
        return -1;
    }
    ~Ex() { if (ex) AMediaExtractor_delete(ex); if (fd >= 0) close(fd); }
};

static bool ProbeRaw(const std::string& path, MediaInfo& mi) {
    Ex e;
    if (!e.open(path)) return false;
    mi = MediaInfo();
    AMediaFormat* f = nullptr;
    if (e.track("video/", &f) >= 0) {
        mi.hasV = true; mi.w = I32(f, AMEDIAFORMAT_KEY_WIDTH, 0); mi.h = I32(f, AMEDIAFORMAT_KEY_HEIGHT, 0);
        int rot = I32(f, "rotation-degrees", 0);
        if (rot == 90 || rot == 270) std::swap(mi.w, mi.h);
        int64_t d = 0; if (AMediaFormat_getInt64(f, AMEDIAFORMAT_KEY_DURATION, &d)) mi.dur = std::max(mi.dur, d / 1e6);
        AMediaFormat_delete(f);
    }
    if (e.track("audio/", &f) >= 0) {
        mi.hasA = true;
        int64_t d = 0; if (AMediaFormat_getInt64(f, AMEDIAFORMAT_KEY_DURATION, &d)) mi.dur = std::max(mi.dur, d / 1e6);
        AMediaFormat_delete(f);
    }
    return mi.hasV || mi.hasA;
}

static bool AudioRaw(const std::string& path, double start, double maxSec, std::vector<float>& out) {
    out.clear();
    Ex e;
    if (!e.open(path)) return false;
    AMediaFormat* f = nullptr; std::string mime;
    int ti = e.track("audio/", &f, &mime);
    if (ti < 0) return false;
    AMediaExtractor_selectTrack(e.ex, ti);
    if (start > 0) AMediaExtractor_seekTo(e.ex, (int64_t)(start * 1e6), AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC);
    AMediaCodec* c = AMediaCodec_createDecoderByType(mime.c_str());
    if (!c || AMediaCodec_configure(c, f, nullptr, nullptr, 0) != AMEDIA_OK || AMediaCodec_start(c) != AMEDIA_OK) { AMediaFormat_delete(f); if (c) AMediaCodec_delete(c); return false; }
    AMediaFormat_delete(f);
    int sr = 44100, ch = 2, enc = 2;   // enc 2 = pcm16, 4 = float
    std::vector<float> src;            // interleaved, source rate
    bool inEnd = false, outEnd = false;
    int guard = 0;
    while (!outEnd && guard++ < 200000) {
        if (!inEnd) {
            ssize_t bi = AMediaCodec_dequeueInputBuffer(c, 2000);
            if (bi >= 0) {
                size_t cap; uint8_t* buf = AMediaCodec_getInputBuffer(c, bi, &cap);
                ssize_t n = AMediaExtractor_readSampleData(e.ex, buf, cap);
                int64_t pts = AMediaExtractor_getSampleTime(e.ex);
                if (n < 0 || pts > (start + maxSec) * 1e6) { AMediaCodec_queueInputBuffer(c, bi, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM); inEnd = true; }
                else { AMediaCodec_queueInputBuffer(c, bi, 0, n, pts, 0); AMediaExtractor_advance(e.ex); }
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t bo = AMediaCodec_dequeueOutputBuffer(c, &info, 2000);
        if (bo == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* of = AMediaCodec_getOutputFormat(c);
            sr = I32(of, AMEDIAFORMAT_KEY_SAMPLE_RATE, sr); ch = std::max(1, I32(of, AMEDIAFORMAT_KEY_CHANNEL_COUNT, ch)); enc = I32(of, "pcm-encoding", 2);
            AMediaFormat_delete(of);
        } else if (bo >= 0) {
            size_t cap; uint8_t* buf = AMediaCodec_getOutputBuffer(c, bo, &cap);
            if (buf && info.size > 0) {
                const uint8_t* p = buf + info.offset;
                if (enc == 4) { const float* fp = (const float*)p; src.insert(src.end(), fp, fp + info.size / 4); }
                else { const int16_t* sp = (const int16_t*)p; for (int i = 0; i < info.size / 2; i++) src.push_back(sp[i] / 32768.0f); }
            }
            AMediaCodec_releaseOutputBuffer(c, bo, false);
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) outEnd = true;
        }
    }
    AMediaCodec_stop(c); AMediaCodec_delete(c);
    // to 44100 Hz stereo
    int64_t nIn = (int64_t)src.size() / ch;
    if (nIn < 2) return false;
    double step = sr / 44100.0;
    int64_t nOut = std::min<int64_t>((int64_t)(nIn / step), (int64_t)(maxSec * 44100));
    out.resize((size_t)nOut * 2);
    for (int64_t i = 0; i < nOut; i++) {
        double p = i * step; int64_t k = (int64_t)p; float u = (float)(p - k);
        int64_t k1 = std::min(nIn - 1, k + 1);
        for (int o = 0; o < 2; o++) {
            int sc = std::min(o, ch - 1);
            out[i * 2 + o] = src[k * ch + sc] * (1 - u) + src[k1 * ch + sc] * u;
        }
    }
    return true;
}

// One decoded frame (YUV 4:2:0, planar or semi-planar) scaled into RGB
static void YuvToRgb(const uint8_t* b, int sw, int sh, int stride, int slice, int fmt, int cropL, int cropT, int cropW, int cropH, int rot,
                     uint8_t* dst, int w, int h) {
    bool planar = fmt == 1;    // 1 = I420 (planar), 0 = NV12 (semi-planar), decided by the caller
    const uint8_t* Y = b;
    const uint8_t* U = b + (size_t)stride * slice;
    const uint8_t* V = planar ? U + (size_t)(stride / 2) * (slice / 2) : nullptr;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        // (x, y) in the output, rotated back into the source
        float u = (x + 0.5f) / w, v = (y + 0.5f) / h, su = u, sv = v;
        if (rot == 90) { su = v; sv = 1 - u; } else if (rot == 180) { su = 1 - u; sv = 1 - v; } else if (rot == 270) { su = 1 - v; sv = u; }
        int sx = cropL + std::min(cropW - 1, (int)(su * cropW)), sy = cropT + std::min(cropH - 1, (int)(sv * cropH));
        int Yv = Y[(size_t)sy * stride + sx], Cb, Cr;
        if (planar) { Cb = U[(size_t)(sy / 2) * (stride / 2) + sx / 2]; Cr = V[(size_t)(sy / 2) * (stride / 2) + sx / 2]; }
        else { const uint8_t* uv = U + (size_t)(sy / 2) * stride + (sx & ~1); Cb = uv[0]; Cr = uv[1]; }
        float yy = 1.164f * (Yv - 16), cb = Cb - 128.0f, cr = Cr - 128.0f;
        uint8_t* d = dst + ((size_t)y * w + x) * 3;
        d[0] = (uint8_t)std::clamp(yy + 1.596f * cr, 0.0f, 255.0f);
        d[1] = (uint8_t)std::clamp(yy - 0.392f * cb - 0.813f * cr, 0.0f, 255.0f);
        d[2] = (uint8_t)std::clamp(yy + 2.017f * cb, 0.0f, 255.0f);
    }
    (void)sw; (void)sh;
}

// Planar (I420) or semi-planar (NV12)? "Flexible" decoder output can be
// either. In NV12 the chroma bytes alternate U,V, so a byte is closer to the
// one two places away than to its neighbour; in I420 it is the other way.
static bool LooksPlanar(const uint8_t* chroma, size_t n) {
    long d1 = 0, d2 = 0;
    for (size_t i = 0; i + 2 < n; i += 3) { d1 += std::abs(chroma[i] - chroma[i + 1]); d2 += std::abs(chroma[i] - chroma[i + 2]); }
    return d1 <= d2;
}

// Android's own software decoder for a mime type (when the phone's one refuses a file)
static const char* SoftDecoder(const std::string& mime) {
    if (mime == "video/avc") return "c2.android.avc.decoder";
    if (mime == "video/hevc") return "c2.android.hevc.decoder";
    if (mime == "video/x-vnd.on2.vp9") return "c2.android.vp9.decoder";
    if (mime == "video/x-vnd.on2.vp8") return "c2.android.vp8.decoder";
    if (mime == "video/av01") return "c2.android.av1.decoder";
    if (mime == "video/mp4v-es") return "c2.android.mpeg4.decoder";
    if (mime == "video/3gpp") return "c2.android.h263.decoder";
    return nullptr;
}
static bool FramesWith(const std::string& path, double t0, double t1, int outW, int fps, std::vector<uint8_t>& rgb, int& w, int& h, int& n, bool soft);
static bool FramesRaw(const std::string& path, double t0, double t1, int outW, int fps, std::vector<uint8_t>& rgb, int& w, int& h, int& n) {
    if (FramesWith(path, t0, t1, outW, fps, rgb, w, h, n, false)) return true;
    LOGI("phone decoder gave no frames, trying the software one");
    return FramesWith(path, t0, t1, outW, fps, rgb, w, h, n, true);
}
static bool FramesWith(const std::string& path, double t0, double t1, int outW, int fps, std::vector<uint8_t>& rgb, int& w, int& h, int& n, bool soft) {
    rgb.clear(); n = 0;
    Ex e;
    if (!e.open(path)) return false;
    AMediaFormat* f = nullptr; std::string mime;
    int ti = e.track("video/", &f, &mime);
    if (ti < 0) return false;
    int vw = I32(f, AMEDIAFORMAT_KEY_WIDTH, 0), vh = I32(f, AMEDIAFORMAT_KEY_HEIGHT, 0), rot = I32(f, "rotation-degrees", 0);
    int dw = (rot == 90 || rot == 270) ? vh : vw, dh = (rot == 90 || rot == 270) ? vw : vh;
    w = std::max(2, std::min(outW, dw) & ~1);
    h = std::max(2, (int)(w * (double)dh / std::max(1, dw)) & ~1);
    AMediaExtractor_selectTrack(e.ex, ti);
    AMediaExtractor_seekTo(e.ex, (int64_t)(t0 * 1e6), AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, 0x7F420888);   // YUV420 flexible
    // decoders refuse odd sizes here (897x450); the real size comes from the stream
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, (vw + 1) & ~1); AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, (vh + 1) & ~1);
    const char* sw = soft ? SoftDecoder(mime) : nullptr;
    if (soft && !sw) { AMediaFormat_delete(f); return false; }
    AMediaCodec* c = sw ? AMediaCodec_createCodecByName(sw) : AMediaCodec_createDecoderByType(mime.c_str());
    if (!c) { LOGI("no decoder for %s", mime.c_str()); AMediaFormat_delete(f); return false; }
    media_status_t cs = AMediaCodec_configure(c, f, nullptr, nullptr, 0);
    if (cs != AMEDIA_OK) {
        // some decoders refuse the asked color format: the track's own format as it is
        AMediaFormat_delete(f);
        f = AMediaExtractor_getTrackFormat(e.ex, ti);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, (vw + 1) & ~1); AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, (vh + 1) & ~1);
        AMediaCodec_delete(c);
        c = sw ? AMediaCodec_createCodecByName(sw) : AMediaCodec_createDecoderByType(mime.c_str());
        cs = c ? AMediaCodec_configure(c, f, nullptr, nullptr, 0) : AMEDIA_ERROR_UNKNOWN;
        if (cs != AMEDIA_OK) {
            // last try: only what a decoder needs (some files carry odd extra keys)
            AMediaFormat* g = AMediaFormat_new();
            AMediaFormat_setString(g, AMEDIAFORMAT_KEY_MIME, mime.c_str());
            AMediaFormat_setInt32(g, AMEDIAFORMAT_KEY_WIDTH, (vw + 1) & ~1); AMediaFormat_setInt32(g, AMEDIAFORMAT_KEY_HEIGHT, (vh + 1) & ~1);
            for (const char* k : { "csd-0", "csd-1", "csd-2" }) { void* d; size_t sz; if (AMediaFormat_getBuffer(f, k, &d, &sz)) AMediaFormat_setBuffer(g, k, d, sz); }
            AMediaFormat_delete(f); f = g;
            if (c) AMediaCodec_delete(c);
            c = sw ? AMediaCodec_createCodecByName(sw) : AMediaCodec_createDecoderByType(mime.c_str());
            cs = c ? AMediaCodec_configure(c, f, nullptr, nullptr, 0) : AMEDIA_ERROR_UNKNOWN;
        }
    }
    if (!c) { AMediaFormat_delete(f); return false; }
    if (cs != AMEDIA_OK || AMediaCodec_start(c) != AMEDIA_OK) { LOGI("decoder configure/start failed %d (%s %dx%d)", (int)cs, mime.c_str(), vw, vh); AMediaFormat_delete(f); AMediaCodec_delete(c); return false; }
    AMediaFormat_delete(f);
    int total = std::max(1, (int)std::ceil((t1 - t0) * fps));
    int outs = 0, empties = 0;
    rgb.resize((size_t)w * h * 3 * total);
    int stride = vw, slice = vh, fmt = 21, cl = 0, ct = 0, cw = vw, ch = vh;
    int layout = -1;             // 1 I420, 0 NV12 (found on the first frame)
    std::vector<uint8_t> last;   // RGB of the latest frame (to fill frames between source frames)
    bool inEnd = false, outEnd = false;
    int guard = 0;
    while (!outEnd && n < total && guard++ < 100000) {
        if (!inEnd) {
            ssize_t bi = AMediaCodec_dequeueInputBuffer(c, 2000);
            if (bi >= 0) {
                size_t cap; uint8_t* buf = AMediaCodec_getInputBuffer(c, bi, &cap);
                ssize_t sz = AMediaExtractor_readSampleData(e.ex, buf, cap);
                int64_t pts = AMediaExtractor_getSampleTime(e.ex);
                if (sz < 0 || pts > (t1 + 0.5) * 1e6) { AMediaCodec_queueInputBuffer(c, bi, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM); inEnd = true; }
                else { AMediaCodec_queueInputBuffer(c, bi, 0, sz, pts, 0); AMediaExtractor_advance(e.ex); }
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t bo = AMediaCodec_dequeueOutputBuffer(c, &info, 2000);
        if (bo == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* of = AMediaCodec_getOutputFormat(c);
            fmt = I32(of, AMEDIAFORMAT_KEY_COLOR_FORMAT, fmt);
            stride = I32(of, "stride", I32(of, AMEDIAFORMAT_KEY_WIDTH, vw));
            slice = I32(of, "slice-height", I32(of, AMEDIAFORMAT_KEY_HEIGHT, vh));
            int32_t l, t, r, b;
            if (AMediaFormat_getRect(of, "crop", &l, &t, &r, &b)) { cl = l; ct = t; cw = r - l + 1; ch = b - t + 1; }
            else { cl = ct = 0; cw = vw; ch = vh; }
            if (stride < cw) stride = cw;
            if (slice < ch) slice = ch;
            AMediaFormat_delete(of);
        } else if (bo >= 0) {
            double pts = info.presentationTimeUs / 1e6;
            outs++; if (info.size <= 0) empties++;
            size_t cap; uint8_t* buf = AMediaCodec_getOutputBuffer(c, bo, &cap);
            if (buf && info.size > 0 && pts >= t0 - 0.5 / fps) {
                std::vector<uint8_t> cur((size_t)w * h * 3);
                if (layout < 0) {
                    if (fmt == 19) layout = 1; else if (fmt == 21) layout = 0;
                    else layout = LooksPlanar(buf + info.offset + (size_t)stride * slice, std::min<size_t>((size_t)stride * (ch / 2), info.size - (size_t)stride * slice)) ? 1 : 0;
                    LOGI("decoder color %d -> %s", fmt, layout ? "I420" : "NV12");
                }
                YuvToRgb(buf + info.offset, vw, vh, stride, slice, layout, cl, ct, cw, ch, rot, cur.data(), w, h);
                // every output slot up to this frame's time shows the latest frame
                while (n < total && t0 + (double)n / fps < pts - 0.5 / fps) {
                    const std::vector<uint8_t>& src = last.empty() ? cur : last;
                    memcpy(&rgb[(size_t)n * w * h * 3], src.data(), src.size()); n++;
                }
                last.swap(cur);
            }
            AMediaCodec_releaseOutputBuffer(c, bo, false);
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) outEnd = true;
        }
    }
    while (n < total && !last.empty()) { memcpy(&rgb[(size_t)n * w * h * 3], last.data(), last.size()); n++; }
    LOGI("frames %s: %d out buffers (%d empty), %d frames, t %.2f-%.2f, guard %d", soft ? "soft" : "phone", outs, empties, n, t0, t1, guard);
    AMediaCodec_stop(c); AMediaCodec_delete(c);
    rgb.resize((size_t)n * w * h * 3);
    return n > 0;
}

// ---------------------------------------------------------------- writer
struct Pending { int track; std::vector<uint8_t> data; AMediaCodecBufferInfo info; };
struct VideoWriter {
    AMediaMuxer* mux = nullptr;
    AMediaCodec *venc = nullptr, *aenc = nullptr;
    int fd = -1, w = 0, h = 0, fps = 30, colorFmt = 21;
    bool semi = true;          // the input layout the encoder really reads: NV12 (true) or I420
    int stride = 0, slice = 0;
    int vTrack = -1, aTrack = -1;
    bool started = false;
    int64_t frame = 0, audioFrames = 0;
    std::deque<Pending> pending;
    std::vector<int16_t> abuf;   // audio waiting for a full input buffer
};

static void Drain(VideoWriter* v, AMediaCodec* c, bool video, bool eos) {
    for (int guard = 0; guard < 1000; guard++) {
        AMediaCodecBufferInfo info;
        ssize_t bo = AMediaCodec_dequeueOutputBuffer(c, &info, eos ? 10000 : 0);
        if (bo == AMEDIACODEC_INFO_TRY_AGAIN_LATER) { if (!eos) return; continue; }
        if (bo == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* of = AMediaCodec_getOutputFormat(c);
            ssize_t t = AMediaMuxer_addTrack(v->mux, of);
            AMediaFormat_delete(of);
            (video ? v->vTrack : v->aTrack) = (int)t;
            if (!v->started && v->vTrack >= 0 && v->aTrack >= 0) {
                AMediaMuxer_start(v->mux); v->started = true;
                for (auto& p : v->pending) AMediaMuxer_writeSampleData(v->mux, p.track == 0 ? v->vTrack : v->aTrack, p.data.data(), &p.info);
                v->pending.clear();
            }
            continue;
        }
        if (bo < 0) continue;
        size_t cap; uint8_t* buf = AMediaCodec_getOutputBuffer(c, bo, &cap);
        bool cfg = info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG;
        if (buf && info.size > 0 && !cfg) {
            if (v->started) AMediaMuxer_writeSampleData(v->mux, video ? v->vTrack : v->aTrack, buf + info.offset, &info);
            else { Pending p; p.track = video ? 0 : 1; p.data.assign(buf + info.offset, buf + info.offset + info.size); p.info = info; p.info.offset = 0; v->pending.push_back(std::move(p)); }
        }
        AMediaCodec_releaseOutputBuffer(c, bo, false);
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) return;
    }
}

VideoWriter* WriterOpen(const std::string& path, int w, int h, int fps) {
    auto* v = new VideoWriter();
    v->w = w; v->h = h; v->fps = fps;
    v->fd = ::open(path.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (v->fd < 0) { delete v; return nullptr; }
    v->mux = AMediaMuxer_new(v->fd, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
    // video
    v->venc = AMediaCodec_createEncoderByType("video/avc");
    bool ok = false;
    for (int cf : { 21, 19 }) {
        AMediaFormat* f = AMediaFormat_new();
        AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "video/avc");
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, w); AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, h);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, cf);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_BIT_RATE, w * h * 6);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_FRAME_RATE, fps);
        AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
        ok = v->venc && AMediaCodec_configure(v->venc, f, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) == AMEDIA_OK;
        AMediaFormat_delete(f);
        if (ok) { v->colorFmt = cf; break; }
    }
    // audio
    v->aenc = AMediaCodec_createEncoderByType("audio/mp4a-latm");
    AMediaFormat* af = AMediaFormat_new();
    AMediaFormat_setString(af, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
    AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_SAMPLE_RATE, 44100); AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
    AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_BIT_RATE, 192000); AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_AAC_PROFILE, 2);
    ok = ok && v->aenc && AMediaCodec_configure(v->aenc, af, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) == AMEDIA_OK;
    AMediaFormat_delete(af);
    ok = ok && AMediaCodec_start(v->venc) == AMEDIA_OK && AMediaCodec_start(v->aenc) == AMEDIA_OK;
    if (ok) {
        // what the encoder reads: software encoders take "flexible" as planar I420
        AMediaFormat* inf = AMediaCodec_getInputFormat(v->venc);
        int cf = inf ? I32(inf, AMEDIAFORMAT_KEY_COLOR_FORMAT, v->colorFmt) : v->colorFmt;
        v->stride = inf ? I32(inf, "stride", w) : w; v->slice = inf ? I32(inf, "slice-height", h) : h;
        if (v->stride < w) v->stride = w;
        if (v->slice < h) v->slice = h;
        v->semi = cf == 21 || cf == 0x7FA30C04;
        LOGI("encoder input color %d (%s) stride %d slice %d", cf, v->semi ? "NV12" : "I420", v->stride, v->slice);
        if (inf) AMediaFormat_delete(inf);
    }
    if (!ok) { LOGI("encoder setup failed"); WriterClose(v); return nullptr; }
    return v;
}

bool WriterFrame(VideoWriter* v, const uint8_t* rgba) {
    ssize_t bi = -1;
    for (int t = 0; t < 200 && bi < 0; t++) { bi = AMediaCodec_dequeueInputBuffer(v->venc, 5000); if (bi < 0) Drain(v, v->venc, true, false); }
    if (bi < 0) return false;
    size_t cap; uint8_t* buf = AMediaCodec_getInputBuffer(v->venc, bi, &cap);
    int w = v->w, h = v->h;
    int st = v->stride, sl = v->slice;
    size_t need = (size_t)st * sl + (size_t)st * (sl / 2);
    if (cap < need) need = (size_t)w * h * 3 / 2, st = w, sl = h;
    if (cap < need) return false;
    uint8_t* Y = buf; uint8_t* C = buf + (size_t)st * sl;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint8_t* p = rgba + ((size_t)y * w + x) * 4;
        Y[(size_t)y * st + x] = (uint8_t)std::clamp((66 * p[0] + 129 * p[1] + 25 * p[2] + 128) / 256 + 16, 0, 255);
    }
    uint8_t* Up = C; uint8_t* Vp = C + (size_t)(st / 2) * (sl / 2);
    for (int y = 0; y < h / 2; y++) for (int x = 0; x < w / 2; x++) {
        int r = 0, g = 0, b = 0;
        for (int k = 0; k < 4; k++) { const uint8_t* p = rgba + ((size_t)(y * 2 + k / 2) * w + x * 2 + (k & 1)) * 4; r += p[0]; g += p[1]; b += p[2]; }
        r /= 4; g /= 4; b /= 4;
        uint8_t U = (uint8_t)std::clamp((-38 * r - 74 * g + 112 * b + 128) / 256 + 128, 0, 255);
        uint8_t V = (uint8_t)std::clamp((112 * r - 94 * g - 18 * b + 128) / 256 + 128, 0, 255);
        if (!v->semi) { Up[(size_t)y * (st / 2) + x] = U; Vp[(size_t)y * (st / 2) + x] = V; }
        else { C[(size_t)y * st + x * 2] = U; C[(size_t)y * st + x * 2 + 1] = V; }
    }
    int64_t pts = v->frame * 1000000LL / v->fps;
    AMediaCodec_queueInputBuffer(v->venc, bi, 0, need, pts, 0);
    v->frame++;
    Drain(v, v->venc, true, false);
    return true;
}

static bool FeedAudio(VideoWriter* v, bool eos) {
    while (v->abuf.size() >= 2048 || eos) {
        ssize_t bi = -1;
        for (int t = 0; t < 200 && bi < 0; t++) { bi = AMediaCodec_dequeueInputBuffer(v->aenc, 5000); if (bi < 0) Drain(v, v->aenc, false, false); }
        if (bi < 0) return false;
        size_t cap; uint8_t* buf = AMediaCodec_getInputBuffer(v->aenc, bi, &cap);
        size_t n = std::min(v->abuf.size(), cap / 2);
        n -= n % 2;
        memcpy(buf, v->abuf.data(), n * 2);
        v->abuf.erase(v->abuf.begin(), v->abuf.begin() + n);
        int64_t pts = v->audioFrames * 1000000LL / 44100;
        v->audioFrames += (int64_t)n / 2;
        bool last = eos && v->abuf.empty();
        AMediaCodec_queueInputBuffer(v->aenc, bi, 0, n * 2, pts, last ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
        Drain(v, v->aenc, false, false);
        if (last) break;
    }
    return true;
}

bool WriterAudio(VideoWriter* v, const float* s, int frames) {
    for (int i = 0; i < frames * 2; i++) v->abuf.push_back((int16_t)std::clamp(s[i] * 32767.0f, -32767.0f, 32767.0f));
    return FeedAudio(v, false);
}

bool WriterClose(VideoWriter* v) {
    bool ok = v->venc && v->aenc;
    if (ok) {
        ssize_t bi = AMediaCodec_dequeueInputBuffer(v->venc, 100000);
        if (bi >= 0) AMediaCodec_queueInputBuffer(v->venc, bi, 0, 0, v->frame * 1000000LL / v->fps, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
        Drain(v, v->venc, true, true);
        FeedAudio(v, true);
        Drain(v, v->aenc, false, true);
    }
    ok = ok && v->started;
    if (v->started) AMediaMuxer_stop(v->mux);
    if (v->mux) AMediaMuxer_delete(v->mux);
    if (v->venc) { AMediaCodec_stop(v->venc); AMediaCodec_delete(v->venc); }
    if (v->aenc) { AMediaCodec_stop(v->aenc); AMediaCodec_delete(v->aenc); }
    if (v->fd >= 0) close(v->fd);
    delete v;
    return ok;
}

// a clip can start later than its file: <file>.start holds the seconds to skip (RANDOM from the
// Internet Archive picks a piece of a long film), the same as the web version
bool MediaProbe(const std::string& path, MediaInfo& mi) {
    if (!ProbeRaw(path, mi)) return false;
    double s = MediaStartOf(path);
    if (s > 0) mi.dur = std::max(0.1, mi.dur - s);
    return true;
}
bool MediaAudio(const std::string& path, double maxSec, std::vector<float>& out) { return AudioRaw(path, MediaStartOf(path), maxSec, out); }
bool MediaFrames(const std::string& path, double t0, double t1, int outW, int fps, std::vector<uint8_t>& rgb, int& w, int& h, int& n) {
    double s = MediaStartOf(path);
    return FramesRaw(path, t0 + s, t1 + s, outW, fps, rgb, w, h, n);
}
