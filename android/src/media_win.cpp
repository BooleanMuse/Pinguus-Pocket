// media_win.cpp — Pinguus Pocket on Windows: clips and the video through Media
// Foundation (part of Windows: nothing to install). Reading: IMFSourceReader
// (audio to 44100 Hz stereo float, video to RGB32 with the video processor);
// writing: IMFSinkWriter, MP4 with H.264 + AAC. Also the live webcam (the LIVE
// CAMERA pad) through the same source reader on a capture device.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <cmath>
#include <algorithm>
#include "media.h"

std::string g_ffmpeg = "", g_ffprobe = "";   // not used on Windows any more (kept for the old switches)

namespace {
template <class T> void Rel(T*& p) { if (p) { p->Release(); p = nullptr; } }
std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}
struct MFInit {   // COM + Media Foundation, once per thread that uses them
    bool ok = false, com = false;
    MFInit() { com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); ok = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL)); }
    ~MFInit() { if (ok) MFShutdown(); if (com) CoUninitialize(); }
};
IMFSourceReader* OpenReader(const std::string& path, bool videoProcessing) {
    IMFAttributes* at = nullptr;
    MFCreateAttributes(&at, 2);
    if (videoProcessing) at->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    IMFSourceReader* r = nullptr;
    HRESULT hr = MFCreateSourceReaderFromURL(Wide(path).c_str(), at, &r);
    Rel(at);
    return SUCCEEDED(hr) ? r : nullptr;
}
bool SetAudioOut(IMFSourceReader* r) {
    IMFMediaType* t = nullptr;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);
    t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 8);
    t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 44100 * 8);
    HRESULT hr = r->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, t);
    Rel(t);
    return SUCCEEDED(hr);
}
bool g_nv12 = false;   // the last SetVideoOut gave NV12 instead of RGB32 (converted by hand then)
bool SetVideoOut(IMFSourceReader* r, UINT32& w, UINT32& h) {
    IMFMediaType* t = nullptr;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    HRESULT hr = r->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t);
    Rel(t);
    if (FAILED(hr)) return false;
    IMFMediaType* cur = nullptr;
    if (FAILED(r->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur))) return false;
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w, &h);
    GUID sub{}; cur->GetGUID(MF_MT_SUBTYPE, &sub);
    g_nv12 = sub == MFVideoFormat_NV12;
    Rel(cur);
    return w > 0 && h > 0 && (sub == MFVideoFormat_RGB32 || g_nv12);
}
// one RGB32 sample -> RGB, scaled to ow x oh (nearest; the pads are small)
void SampleToRGB(IMFSample* s, UINT32 w, UINT32 h, int ow, int oh, uint8_t* out, bool nv12 = false) {
    IMFMediaBuffer* b = nullptr;
    if (FAILED(s->ConvertToContiguousBuffer(&b))) return;
    BYTE* p = nullptr; LONG pitch = (LONG)w * (nv12 ? 1 : 4);
    IMF2DBuffer* b2 = nullptr;
    bool locked2d = !nv12 && SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&b2))) && SUCCEEDED(b2->Lock2D(&p, &pitch));
    DWORD len = 0;
    if (!locked2d) { Rel(b2); b->Lock(&p, nullptr, &len); }
    if (nv12) {   // Y plane, then U V interleaved (the plane may be taller than h: find it from the size)
        if (len >= (DWORD)w * h * 3 / 2) {
            DWORD rows = (DWORD)(len * 2 / 3) / w;
            const BYTE* uv = p + (size_t)w * rows;
            for (int y = 0; y < oh; y++) for (int x = 0; x < ow; x++) {
                int sx = x * (int)w / ow, sy = y * (int)h / oh;
                float Y = p[(size_t)sy * w + sx] - 16.0f, U = uv[(size_t)(sy / 2) * w + (sx & ~1)] - 128.0f, V = uv[(size_t)(sy / 2) * w + (sx & ~1) + 1] - 128.0f;
                *out++ = (uint8_t)std::clamp(1.164f * Y + 1.596f * V, 0.0f, 255.0f);
                *out++ = (uint8_t)std::clamp(1.164f * Y - 0.392f * U - 0.813f * V, 0.0f, 255.0f);
                *out++ = (uint8_t)std::clamp(1.164f * Y + 2.017f * U, 0.0f, 255.0f);
            }
        }
        b->Unlock(); Rel(b);
        return;
    }
    for (int y = 0; y < oh; y++) {
        const BYTE* row = p + (LONG)((size_t)y * h / oh) * pitch;
        for (int x = 0; x < ow; x++) {
            const BYTE* q = row + ((size_t)x * w / ow) * 4;
            *out++ = q[2]; *out++ = q[1]; *out++ = q[0];
        }
    }
    if (locked2d) b2->Unlock2D(); else b->Unlock();
    Rel(b2); Rel(b);
}
}  // namespace

static bool ProbeRaw(const std::string& path, MediaInfo& mi) {
    MFInit mf; if (!mf.ok) return false;
    IMFSourceReader* r = OpenReader(path, true);
    if (!r) return false;
    PROPVARIANT v; PropVariantInit(&v);
    if (SUCCEEDED(r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v)) && v.vt == VT_UI8) mi.dur = v.uhVal.QuadPart / 1e7;
    PropVariantClear(&v);
    IMFMediaType* t = nullptr;
    if (SUCCEEDED(r->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &t))) { mi.hasA = true; Rel(t); }
    if (SUCCEEDED(r->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &t))) {
        UINT32 w = 0, h = 0; MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
        mi.hasV = w > 0 && h > 0; mi.w = (int)w; mi.h = (int)h;
        Rel(t);
    }
    Rel(r);
    return mi.hasA || mi.hasV;
}

static bool AudioRaw(const std::string& path, double start, double maxSec, std::vector<float>& out) {
    MFInit mf; if (!mf.ok) return false;
    IMFSourceReader* r = OpenReader(path, false);
    if (!r) return false;
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
    if (!SetAudioOut(r)) { Rel(r); return false; }
    if (start > 0) { PROPVARIANT ps; PropVariantInit(&ps); ps.vt = VT_I8; ps.hVal.QuadPart = (LONGLONG)(start * 1e7); r->SetCurrentPosition(GUID_NULL, ps); }
    size_t want = (size_t)(maxSec * 44100) * 2;
    out.clear();
    while (out.size() < want) {
        DWORD flags = 0; IMFSample* s = nullptr;
        if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &s))) break;
        if (s) {
            IMFMediaBuffer* b = nullptr;
            if (SUCCEEDED(s->ConvertToContiguousBuffer(&b))) {
                BYTE* p = nullptr; DWORD len = 0;
                if (SUCCEEDED(b->Lock(&p, nullptr, &len))) { const float* f = (const float*)p; out.insert(out.end(), f, f + len / 4); b->Unlock(); }
                Rel(b);
            }
            Rel(s);
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    if (out.size() > want) out.resize(want);
    out.resize(out.size() & ~(size_t)1);
    Rel(r);
    return !out.empty();
}

static bool FramesRaw(const std::string& path, double t0, double t1, int outW, int fps, std::vector<uint8_t>& rgb, int& w, int& h, int& n) {
    n = 0;
    MFInit mf; if (!mf.ok) return false;
    IMFSourceReader* r = OpenReader(path, true);
    if (!r) return false;
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    r->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    UINT32 vw = 0, vh = 0;
    if (!SetVideoOut(r, vw, vh)) { Rel(r); return false; }
    w = std::max(2, std::min(outW, (int)vw) & ~1); h = std::max(2, (int)std::lround((double)w * vh / vw) & ~1);
    {   // let the video processor make them small (much faster than converting full frames)
        IMFMediaType* t = nullptr; MFCreateMediaType(&t);
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        MFSetAttributeSize(t, MF_MT_FRAME_SIZE, (UINT32)w, (UINT32)h);
        if (SUCCEEDED(r->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t))) {
            IMFMediaType* cur = nullptr;
            if (SUCCEEDED(r->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur))) {
                UINT32 cw = 0, chh = 0; GUID sub{}; MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &cw, &chh); cur->GetGUID(MF_MT_SUBTYPE, &sub);
                if (sub == MFVideoFormat_RGB32 && cw && chh) { vw = cw; vh = chh; g_nv12 = false; }
                else SetVideoOut(r, vw, vh);   // not RGB32 that size: back to full frames
                Rel(cur);
            }
        }
        Rel(t);
    }
    int count = std::max(1, (int)std::ceil((t1 - t0) * fps));
    rgb.assign((size_t)w * h * 3 * count, 0);
    PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = (LONGLONG)(t0 * 1e7);
    r->SetCurrentPosition(GUID_NULL, pos);
    IMFSample* lastS = nullptr; double lastT = -1;
    while (n < count) {
        DWORD flags = 0; LONGLONG ts = 0; IMFSample* s = nullptr;
        if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &s))) break;
        if (s) {   // each frame shows the last picture that started before it
            double t = ts / 1e7;
            while (n < count && t0 + (double)n / fps < t - 1e-4) { SampleToRGB(lastS ? lastS : s, vw, vh, w, h, &rgb[(size_t)n * w * h * 3], g_nv12); n++; }
            Rel(lastS); lastS = s; lastT = t;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    while (lastS && n < count && t0 + (double)n / fps <= lastT + 0.1) { SampleToRGB(lastS, vw, vh, w, h, &rgb[(size_t)n * w * h * 3], g_nv12); n++; }
    Rel(lastS);
    rgb.resize((size_t)w * h * 3 * n);
    Rel(r);
    return n > 0;
}

// ---- the video: MP4 H.264 + AAC
struct VideoWriter {
    IMFSinkWriter* sw = nullptr; DWORD vs = 0, as = 0; int w = 0, h = 0, fps = 30;
    int64_t frame = 0, audioFrames = 0;
    std::vector<int16_t> pend;   // AAC wants whole blocks: 1024 frames at a time
    MFInit* mf = nullptr;
};
VideoWriter* WriterOpen(const std::string& path, int w, int h, int fps) {
    VideoWriter* v = new VideoWriter();
    v->mf = new MFInit();
    v->w = w; v->h = h; v->fps = fps;
    IMFAttributes* at = nullptr;
    MFCreateAttributes(&at, 1);
    at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    DeleteFileW(Wide(path).c_str());
    HRESULT hr = MFCreateSinkWriterFromURL(Wide(path).c_str(), nullptr, at, &v->sw);
    Rel(at);
    auto fail = [&]() { Rel(v->sw); delete v->mf; delete v; return (VideoWriter*)nullptr; };
    if (FAILED(hr)) return fail();
    IMFMediaType *o = nullptr, *in = nullptr;
    MFCreateMediaType(&o);
    o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); o->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    o->SetUINT32(MF_MT_AVG_BITRATE, w * h > 1000000 ? 6000000 : 4000000);
    o->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(o, MF_MT_FRAME_SIZE, w, h); MFSetAttributeRatio(o, MF_MT_FRAME_RATE, fps, 1); MFSetAttributeRatio(o, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    hr = v->sw->AddStream(o, &v->vs); Rel(o);
    if (FAILED(hr)) return fail();
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    in->SetUINT32(MF_MT_DEFAULT_STRIDE, (UINT32)(w * 4));
    MFSetAttributeSize(in, MF_MT_FRAME_SIZE, w, h); MFSetAttributeRatio(in, MF_MT_FRAME_RATE, fps, 1); MFSetAttributeRatio(in, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    hr = v->sw->SetInputMediaType(v->vs, in, nullptr); Rel(in);
    if (FAILED(hr)) return fail();
    MFCreateMediaType(&o);
    o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); o->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    o->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); o->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
    o->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2); o->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);
    hr = v->sw->AddStream(o, &v->as); Rel(o);
    if (FAILED(hr)) return fail();
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2); in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4); in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 44100 * 4);
    hr = v->sw->SetInputMediaType(v->as, in, nullptr); Rel(in);
    if (FAILED(hr)) return fail();
    if (FAILED(v->sw->BeginWriting())) return fail();
    return v;
}
static bool WriteBuf(IMFSinkWriter* sw, DWORD stream, const void* data, DWORD bytes, LONGLONG t, LONGLONG d) {
    IMFMediaBuffer* b = nullptr; IMFSample* s = nullptr;
    if (FAILED(MFCreateMemoryBuffer(bytes, &b))) return false;
    BYTE* p = nullptr; b->Lock(&p, nullptr, nullptr); memcpy(p, data, bytes); b->Unlock(); b->SetCurrentLength(bytes);
    MFCreateSample(&s); s->AddBuffer(b); s->SetSampleTime(t); s->SetSampleDuration(d);
    HRESULT hr = sw->WriteSample(stream, s);
    Rel(s); Rel(b);
    return SUCCEEDED(hr);
}
bool WriterFrame(VideoWriter* v, const uint8_t* rgba) {
    if (!v) return false;
    std::vector<uint8_t> bgra((size_t)v->w * v->h * 4);
    for (size_t i = 0; i < (size_t)v->w * v->h; i++) { bgra[i * 4] = rgba[i * 4 + 2]; bgra[i * 4 + 1] = rgba[i * 4 + 1]; bgra[i * 4 + 2] = rgba[i * 4]; bgra[i * 4 + 3] = 255; }
    LONGLONG d = 10000000LL / v->fps;
    return WriteBuf(v->sw, v->vs, bgra.data(), (DWORD)bgra.size(), v->frame++ * d, d);
}
bool WriterAudio(VideoWriter* v, const float* st, int frames) {
    if (!v) return false;
    for (int i = 0; i < frames * 2; i++) v->pend.push_back((int16_t)std::lround(std::clamp(st[i], -1.0f, 1.0f) * 32767));
    while (v->pend.size() >= 2048) {
        LONGLONG t = v->audioFrames * 10000000LL / 44100, d = 1024 * 10000000LL / 44100;
        if (!WriteBuf(v->sw, v->as, v->pend.data(), 4096, t, d)) return false;
        v->pend.erase(v->pend.begin(), v->pend.begin() + 2048);
        v->audioFrames += 1024;
    }
    return true;
}
bool WriterClose(VideoWriter* v) {
    if (!v) return false;
    if (!v->pend.empty()) { v->pend.resize(2048, 0); WriteBuf(v->sw, v->as, v->pend.data(), 4096, v->audioFrames * 10000000LL / 44100, 1024 * 10000000LL / 44100); }
    bool ok = SUCCEEDED(v->sw->Finalize());
    Rel(v->sw);
    delete v->mf; delete v;
    return ok;
}

// ---- the LIVE CAMERA pad on the PC: a webcam, read on its own thread
void CamPushRGBExt(const uint8_t* rgb, int w, int h);   // pads.cpp
namespace {
std::atomic<bool> g_camRun{ false };
std::thread g_camThread;
void CamLoop(int which) {
    MFInit mf;
    IMFAttributes* at = nullptr; MFCreateAttributes(&at, 1);
    at->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devs = nullptr; UINT32 nd = 0;
    MFEnumDeviceSources(at, &devs, &nd); Rel(at);
    if (nd == 0) { g_camRun = false; return; }
    IMFMediaSource* src = nullptr;
    devs[std::min<UINT32>((UINT32)which, nd - 1)]->ActivateObject(IID_PPV_ARGS(&src));
    for (UINT32 i = 0; i < nd; i++) devs[i]->Release();
    CoTaskMemFree(devs);
    if (!src) { g_camRun = false; return; }
    IMFAttributes* ra = nullptr; MFCreateAttributes(&ra, 1);
    ra->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    IMFSourceReader* r = nullptr;
    MFCreateSourceReaderFromMediaSource(src, ra, &r); Rel(ra);
    UINT32 vw = 0, vh = 0;
    if (!r || !SetVideoOut(r, vw, vh)) { Rel(r); src->Shutdown(); Rel(src); g_camRun = false; return; }
    int ow = 320, oh = std::max(2, (int)(320.0 * vh / vw) & ~1);
    std::vector<uint8_t> rgb((size_t)ow * oh * 3);
    DWORD last = 0;
    while (g_camRun) {
        DWORD flags = 0; IMFSample* s = nullptr;
        if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, nullptr, &s))) break;
        if (s) {
            if (GetTickCount() - last >= 45) { last = GetTickCount(); SampleToRGB(s, vw, vh, ow, oh, rgb.data(), g_nv12); CamPushRGBExt(rgb.data(), ow, oh); }
            Rel(s);
        }
    }
    Rel(r); src->Shutdown(); Rel(src);
}
}  // namespace
void PcCamStart(int which) {
    if (g_camRun) { g_camRun = false; if (g_camThread.joinable()) g_camThread.join(); }
    g_camRun = true;
    g_camThread = std::thread(CamLoop, which);
}
void PcCamStop() { g_camRun = false; if (g_camThread.joinable()) g_camThread.join(); }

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
