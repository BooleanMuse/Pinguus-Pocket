// media_web.cpp — Pinguus Pocket in the browser: the video writer goes to
// web/pocket.js (WebCodecs H.264 + AAC/Opus, MP4 made in JavaScript). Reading
// clips is asynchronous there too (see the PLATFORM_WEB parts of pads.cpp), so
// the blocking readers below are never used on the web.
#include "media.h"
#include <emscripten.h>

bool MediaProbe(const std::string&, MediaInfo&) { return false; }
bool MediaAudio(const std::string&, double, std::vector<float>&) { return false; }
bool MediaFrames(const std::string&, double, double, int, int, std::vector<uint8_t>&, int&, int&, int&) { return false; }

EM_JS(int, js_writer_open, (const char* path, int w, int h, int fps), { return Module.PP.writerOpen(UTF8ToString(path), w, h, fps); });
EM_JS(int, js_writer_frame, (int id, const uint8_t* rgba, int bytes), { return Module.PP.writerFrame(id, HEAPU8.subarray(rgba, rgba + bytes)); });
EM_JS(int, js_writer_audio, (int id, const float* st, int frames), { return Module.PP.writerAudio(id, HEAPF32.subarray(st >> 2, (st >> 2) + frames * 2), frames); });
EM_JS(int, js_writer_close, (int id), { return Module.PP.writerClose(id); });

struct VideoWriter { int id = 0, w = 0, h = 0; };

VideoWriter* WriterOpen(const std::string& path, int w, int h, int fps) {
    int id = js_writer_open(path.c_str(), w, h, fps);
    if (id <= 0) return nullptr;
    return new VideoWriter{ id, w, h };
}
bool WriterFrame(VideoWriter* vw, const uint8_t* rgba) { return vw && js_writer_frame(vw->id, rgba, vw->w * vw->h * 4); }
bool WriterAudio(VideoWriter* vw, const float* stereo, int frames) { return vw && frames > 0 && js_writer_audio(vw->id, stereo, frames); }
bool WriterClose(VideoWriter* vw) {   // the MP4 is finished in the background; SAVE / SHARE wait for it
    if (!vw) return false;
    bool ok = js_writer_close(vw->id);
    delete vw;
    return ok;
}
