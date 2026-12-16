// media.h — reading clips and writing the video, for Pinguus Pocket.
// Android: the phone's own decoders / encoder (NDK MediaExtractor, MediaCodec,
// MediaMuxer). PC (for testing): ffmpeg.
#pragma once
#include <string>
#include <vector>
#include <cstdint>

struct MediaInfo {
    bool hasV = false, hasA = false;
    int w = 0, h = 0;
    double dur = 0;
};

bool MediaProbe(const std::string& path, MediaInfo& mi);
// seconds to skip at the start of a clip (<file>.start, written by RANDOM), 0 if none
#include <fstream>
inline double MediaStartOf(const std::string& path) { std::ifstream f(path + ".start"); double s = 0; if (f >> s && s > 0) return s; return 0; }
// Stereo float at 44100 Hz, interleaved, at most maxSec seconds
bool MediaAudio(const std::string& path, double maxSec, std::vector<float>& out);
// RGB frames of [t0, t1) at `fps`, `outW` wide (height keeps the shape, even)
bool MediaFrames(const std::string& path, double t0, double t1, int outW, int fps,
                 std::vector<uint8_t>& rgb, int& w, int& h, int& n);

// MP4 (H.264 + AAC). Frames are RGBA, top row first.
struct VideoWriter;
VideoWriter* WriterOpen(const std::string& path, int w, int h, int fps);
bool WriterFrame(VideoWriter* vw, const uint8_t* rgba);
bool WriterAudio(VideoWriter* vw, const float* stereo, int frames);   // 44100 Hz
bool WriterClose(VideoWriter* vw);
