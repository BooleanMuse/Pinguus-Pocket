// media_desktop.cpp — the PC version of media.h, through ffmpeg (for testing).
#include "media.h"
#include "../../src/Platform.h"
#include "../../src/Json.h"
#include <cstdio>
#include <cstring>
#include <algorithm>

std::string g_ffmpeg = "ffmpeg", g_ffprobe = "ffprobe";

bool MediaProbe(const std::string& path, MediaInfo& mi) {
    std::string out;
    if (plat::Run(plat::Q(g_ffprobe) + " -v error -print_format json -show_format -show_streams " + plat::Q(path), &out) != 0) return false;
    size_t b = out.find('{');
    if (b == std::string::npos) return false;
    bool ok = false;
    Json j = Json::parse(out.substr(b), &ok);
    if (!ok) return false;
    mi = MediaInfo();
    mi.dur = atof(j["format"].str("duration", "0").c_str());
    for (auto& s : j["streams"].a) {
        std::string t = s.str("codec_type");
        if (t == "video" && !mi.hasV) { mi.hasV = true; mi.w = s.inum("width"); mi.h = s.inum("height"); }
        if (t == "audio") mi.hasA = true;
    }
    return mi.hasV || mi.hasA;
}

static std::string ReadAll(const std::string& cmd, size_t expect) {
    std::string out;
    plat::RPipe* p = plat::OpenReadPipe(cmd);
    if (!p) return out;
    size_t chunk = std::max<size_t>(1 << 20, expect + 64);
    for (;;) {
        size_t at = out.size();
        out.resize(at + chunk);
        size_t got = plat::RPipeRead(p, &out[at], chunk);
        out.resize(at + got);
        if (got < chunk) break;
    }
    plat::RPipeClose(p);
    return out;
}

bool MediaAudio(const std::string& path, double maxSec, std::vector<float>& out) {
    char t[32]; snprintf(t, sizeof(t), " -t %.3f", maxSec);
    std::string raw = ReadAll(plat::Q(g_ffmpeg) + " -v error" + t + " -i " + plat::Q(path) + " -vn -ac 2 -ar 44100 -f f32le -", (size_t)(maxSec * 44100 * 8));
    out.assign((const float*)raw.data(), (const float*)raw.data() + raw.size() / 4);
    return out.size() >= 2;
}

bool MediaFrames(const std::string& path, double t0, double t1, int outW, int fps, std::vector<uint8_t>& rgb, int& w, int& h, int& n) {
    MediaInfo mi;
    if (!MediaProbe(path, mi) || !mi.hasV) return false;
    w = std::max(2, std::min(outW, mi.w) & ~1);
    h = std::max(2, (int)(w * (double)mi.h / std::max(1, mi.w)) & ~1);
    char a[96]; snprintf(a, sizeof(a), " -ss %.3f -t %.3f", t0, std::max(0.04, t1 - t0));
    std::string raw = ReadAll(plat::Q(g_ffmpeg) + " -v error" + a + " -i " + plat::Q(path) + " -an -vf fps=" + std::to_string(fps) +
                              ",scale=" + std::to_string(w) + ":" + std::to_string(h) + " -f rawvideo -pix_fmt rgb24 -", (size_t)w * h * 3 * 60);
    size_t fs = (size_t)w * h * 3;
    n = (int)(raw.size() / fs);
    rgb.assign(raw.begin(), raw.begin() + (size_t)n * fs);
    return n > 0;
}

struct VideoWriter { plat::Pipe* pipe = nullptr; std::string path, tmp, wav, log; int w, h, fps; std::vector<float> audio; };

VideoWriter* WriterOpen(const std::string& path, int w, int h, int fps) {
    auto* v = new VideoWriter();
    v->path = path; v->tmp = path + ".v.mp4"; v->wav = path + ".a.wav"; v->log = path + ".log"; v->w = w; v->h = h; v->fps = fps;
    v->pipe = plat::OpenWritePipe(plat::Q(g_ffmpeg) + " -v error -y -f rawvideo -pix_fmt rgba -s " + std::to_string(w) + "x" + std::to_string(h) +
                                  " -r " + std::to_string(fps) + " -i - -c:v libx264 -preset veryfast -crf 18 -pix_fmt yuv420p " + plat::Q(v->tmp), v->log);
    if (!v->pipe) { delete v; return nullptr; }
    return v;
}
bool WriterFrame(VideoWriter* v, const uint8_t* rgba) { return plat::PipeWrite(v->pipe, rgba, (size_t)v->w * v->h * 4); }
bool WriterAudio(VideoWriter* v, const float* s, int frames) { v->audio.insert(v->audio.end(), s, s + frames * 2); return true; }
bool WriterClose(VideoWriter* v) {
    bool ok = plat::PipeClose(v->pipe) == 0;
    // 16-bit WAV, then the two muxed into the final file
    FILE* f = plat::FOpen(v->wav, "wb");
    if (f) {
        uint32_t n = (uint32_t)(v->audio.size() / 2);
        auto u32 = [&](uint32_t x) { fwrite(&x, 4, 1, f); }; auto u16 = [&](uint16_t x) { fwrite(&x, 2, 1, f); };
        fwrite("RIFF", 1, 4, f); u32(36 + n * 4); fwrite("WAVEfmt ", 1, 8, f); u32(16); u16(1); u16(2); u32(44100); u32(44100 * 4); u16(4); u16(16);
        fwrite("data", 1, 4, f); u32(n * 4);
        for (float x : v->audio) { int16_t s = (int16_t)std::max(-32767.0f, std::min(32767.0f, x * 32767)); fwrite(&s, 2, 1, f); }
        fclose(f);
    }
    ok = ok && plat::Run(plat::Q(g_ffmpeg) + " -v error -y -i " + plat::Q(v->tmp) + " -i " + plat::Q(v->wav) + " -c:v copy -c:a aac -b:a 256k -shortest " + plat::Q(v->path)) == 0;
    plat::Remove(v->tmp); plat::Remove(v->wav); plat::Remove(v->log);
    delete v;
    return ok;
}
