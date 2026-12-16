// grab_win.cpp — GRAB ANOTHER APP on Windows: the picture of a window you pick
// (PrintWindow: even when it is covered) and the sound the PC plays (WASAPI
// loopback), 30 s at most, into an MP4 (media_win.cpp's writer) that goes to a pad.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wininet.h>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <functional>
#include "media.h"

struct PcWindow { void* hwnd; std::string title; };

namespace {
const GUID kFloatSub = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };   // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
std::atomic<int> g_state{ 0 };   // 0 idle, 1 grabbing, 2 done (result ready), 3 failed
std::atomic<bool> g_stop{ false };
std::thread g_thr;
std::string g_result, g_out;
std::mutex g_m;
template <class T> void Rel(T*& p) { if (p) { p->Release(); p = nullptr; } }
std::string Utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}
BOOL CALLBACK EnumProc(HWND h, LPARAM lp) {
    auto* v = (std::vector<PcWindow>*)lp;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || IsIconic(h)) return TRUE;
    wchar_t t[256]; int n = GetWindowTextW(h, t, 256);
    if (n <= 0) return TRUE;
    RECT r; GetClientRect(h, &r);
    if (r.right - r.left < 120 || r.bottom - r.top < 90) return TRUE;
    std::string s = Utf8(t);
    if (s.find("Pinguus Pocket") != std::string::npos || s == "Program Manager") return TRUE;
    v->push_back({ (void*)h, s });
    return TRUE;
}

// the sound of the PC (what the speakers play), as 44100 Hz stereo float
struct Loopback {
    IAudioClient* ac = nullptr; IAudioCaptureClient* cc = nullptr; IMMDevice* dev = nullptr;
    WAVEFORMATEX* wf = nullptr; bool isFloat = true; int ch = 2, rate = 48000; double pos = 0;
    std::vector<float> carry;   // resampler state: the frames not used yet
    // capture: a sound input (a microphone, the KO II's USB sound: the first whose name has nameHas; "" = the default one)
    bool open(bool capture = false, const std::string& nameHas = std::string()) {
        IMMDeviceEnumerator* en = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) return false;
        HRESULT hr = E_FAIL;
        if (capture && !nameHas.empty()) {
            static const PROPERTYKEY kFriendly = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };   // PKEY_Device_FriendlyName
            IMMDeviceCollection* col = nullptr; UINT n = 0;
            if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) && SUCCEEDED(col->GetCount(&n))) {
                std::string want = nameHas; for (auto& c : want) c = (char)toupper((unsigned char)c);
                for (UINT i = 0; i < n && !dev; i++) {
                    IMMDevice* d = nullptr; IPropertyStore* ps = nullptr;
                    if (FAILED(col->Item(i, &d))) continue;
                    bool match = false;
                    if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
                        PROPVARIANT v; PropVariantInit(&v);
                        if (SUCCEEDED(ps->GetValue(kFriendly, &v)) && v.vt == VT_LPWSTR) { std::string nm = Utf8(v.pwszVal); for (auto& c : nm) c = (char)toupper((unsigned char)c); match = nm.find(want) != std::string::npos; }
                        PropVariantClear(&v); Rel(ps);
                    }
                    if (match) dev = d; else Rel(d);
                }
            }
            Rel(col);
            hr = dev ? S_OK : E_FAIL;
        } else hr = en->GetDefaultAudioEndpoint(capture ? eCapture : eRender, eConsole, &dev);
        Rel(en);
        if (FAILED(hr) || FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac))) return false;
        ac->GetMixFormat(&wf);
        ch = wf->nChannels; rate = (int)wf->nSamplesPerSec;
        isFloat = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT || (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && IsEqualGUID(((WAVEFORMATEXTENSIBLE*)wf)->SubFormat, kFloatSub));
        if (FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, capture ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, wf, nullptr))) return false;
        if (FAILED(ac->GetService(__uuidof(IAudioCaptureClient), (void**)&cc))) return false;
        return SUCCEEDED(ac->Start());
    }
    // reads what came and appends it at 44100 Hz
    void read(std::vector<float>& out) {
        UINT32 n = 0;
        while (cc && SUCCEEDED(cc->GetNextPacketSize(&n)) && n > 0) {
            BYTE* d = nullptr; UINT32 fr = 0; DWORD fl = 0;
            if (FAILED(cc->GetBuffer(&d, &fr, &fl, nullptr, nullptr))) break;
            for (UINT32 i = 0; i < fr; i++) {
                float l = 0, r = 0;
                if (!(fl & AUDCLNT_BUFFERFLAGS_SILENT)) {
                    if (isFloat) { const float* f = (const float*)d + (size_t)i * ch; l = f[0]; r = ch > 1 ? f[1] : f[0]; }
                    else { const int16_t* f = (const int16_t*)d + (size_t)i * ch; l = f[0] / 32768.0f; r = ch > 1 ? f[1] / 32768.0f : l; }
                }
                carry.push_back(l); carry.push_back(r);
            }
            cc->ReleaseBuffer(fr);
        }
        double step = rate / 44100.0;   // linear resampling to 44100
        size_t frames = carry.size() / 2;
        while (pos + 1 < frames) {
            size_t j = (size_t)pos; double f = pos - j;
            out.push_back((float)(carry[j * 2] * (1 - f) + carry[j * 2 + 2] * f));
            out.push_back((float)(carry[j * 2 + 1] * (1 - f) + carry[j * 2 + 3] * f));
            pos += step;
        }
        size_t keep = (size_t)pos;
        if (keep > 0) { carry.erase(carry.begin(), carry.begin() + std::min(keep, frames) * 2); pos -= (double)std::min(keep, frames); }
    }
    void close() { if (ac) ac->Stop(); Rel(cc); Rel(ac); Rel(dev); if (wf) { CoTaskMemFree(wf); wf = nullptr; } }
};

void GrabLoop(HWND hwnd, std::string path) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    RECT rc; GetClientRect(hwnd, &rc);
    int sw = std::max(16, (int)(rc.right - rc.left)), sh = std::max(16, (int)(rc.bottom - rc.top));
    double k = std::min(1.0, 960.0 / std::max(sw, sh));
    int ow = std::max(16, (int)(sw * k)) & ~1, oh = std::max(16, (int)(sh * k)) & ~1;
    HDC screen = GetDC(nullptr);
    HDC full = CreateCompatibleDC(screen), small = CreateCompatibleDC(screen);
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(bi.bmiHeader); bi.bmiHeader.biWidth = ow; bi.bmiHeader.biHeight = -oh; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP fullBmp = CreateCompatibleBitmap(screen, sw, sh);
    HBITMAP smallBmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(full, fullBmp); SelectObject(small, smallBmp);
    SetStretchBltMode(small, HALFTONE);
    VideoWriter* vw = WriterOpen(path, ow, oh, 30);
    Loopback lb; bool sound = lb.open();
    std::vector<uint8_t> rgba((size_t)ow * oh * 4);
    std::vector<float> aud;
    int64_t frames = 0, audioFrames = 0;
    DWORD t0 = GetTickCount();
    bool ok = vw != nullptr;
    while (ok && !g_stop && GetTickCount() - t0 < 30000 && IsWindow(hwnd)) {
        DWORD now = GetTickCount() - t0;
        // the sound: what came, and silence where the PC played nothing (loopback sends nothing then)
        aud.clear();
        if (sound) lb.read(aud);
        WriterAudio(vw, aud.data(), (int)(aud.size() / 2)); audioFrames += (int64_t)(aud.size() / 2);
        int64_t want = (int64_t)now * 44100 / 1000 - 4410;
        if (audioFrames < want) { std::vector<float> z((size_t)(want - audioFrames) * 2, 0.0f); WriterAudio(vw, z.data(), (int)(want - audioFrames)); audioFrames = want; }
        // the picture: 30 a second by the clock
        while (frames * 1000 / 30 <= (int64_t)now) {
            if (!PrintWindow(hwnd, full, 3)) BitBlt(full, 0, 0, sw, sh, screen, rc.left, rc.top, SRCCOPY);   // PW_CLIENTONLY | PW_RENDERFULLCONTENT
            StretchBlt(small, 0, 0, ow, oh, full, 0, 0, sw, sh, SRCCOPY);
            GdiFlush();
            const uint8_t* b = (const uint8_t*)bits;
            for (size_t i = 0; i < (size_t)ow * oh; i++) { rgba[i * 4] = b[i * 4 + 2]; rgba[i * 4 + 1] = b[i * 4 + 1]; rgba[i * 4 + 2] = b[i * 4]; rgba[i * 4 + 3] = 255; }
            WriterFrame(vw, rgba.data());
            frames++;
        }
        Sleep(10);
    }
    lb.close();
    bool written = vw && WriterClose(vw) && frames > 0;
    DeleteObject(fullBmp); DeleteObject(smallBmp); DeleteDC(full); DeleteDC(small); ReleaseDC(nullptr, screen);
    CoUninitialize();
    std::lock_guard<std::mutex> l(g_m);
    g_result = written ? path : (vw ? "the video could not be written" : "the video encoder did not start");
    g_state = written ? 2 : 3;
}
// ---- RECORD: a sound input into a WAV (44100 Hz stereo 16-bit), 30 s at most
std::atomic<int> g_micSt{ 0 };   // 0 idle, 1 recording, 2 done, 3 failed
std::atomic<bool> g_micStop{ false };
std::thread g_micThr;
std::string g_micRes;
void MicLoop(Loopback* lb, std::string path) {
    std::vector<float> all, part;
    DWORD t0 = GetTickCount();
    while (!g_micStop && GetTickCount() - t0 < 30000) { part.clear(); lb->read(part); all.insert(all.end(), part.begin(), part.end()); Sleep(10); }
    lb->close(); delete lb;
    CoUninitialize();
    bool ok = all.size() >= 2 * 4410;
    if (ok) {
        std::ofstream f(path, std::ios::binary);
        uint32_t bytes = (uint32_t)(all.size() * 2);
        auto u32 = [&](uint32_t x) { f.write((const char*)&x, 4); };
        auto u16 = [&](uint16_t x) { f.write((const char*)&x, 2); };
        f.write("RIFF", 4); u32(36 + bytes); f.write("WAVEfmt ", 8); u32(16); u16(1); u16(2); u32(44100); u32(44100 * 4); u16(4); u16(16); f.write("data", 4); u32(bytes);
        for (float x : all) { int16_t v = (int16_t)std::lround(std::clamp(x, -1.0f, 1.0f) * 32767); f.write((const char*)&v, 2); }
        ok = (bool)f;
    }
    std::lock_guard<std::mutex> l(g_m);
    g_micRes = ok ? path : "nothing was recorded";
    g_micSt = ok ? 2 : 3;
}
}  // namespace

bool PcMicStart(const std::string& nameHas, const std::string& path) {
    if (g_micSt == 1) return false;
    if (g_micThr.joinable()) g_micThr.join();
    g_micStop = false;
    std::atomic<int> opened{ 0 };
    // the device is opened on the recording thread (COM per thread); this waits for it
    g_micSt = 1;
    g_micThr = std::thread([nameHas, path, &opened] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Loopback* lb = new Loopback();
        if (!lb->open(true, nameHas)) { lb->close(); delete lb; CoUninitialize(); g_micSt = 0; opened = 2; return; }
        opened = 1;
        MicLoop(lb, path);
    });
    while (opened == 0) Sleep(2);
    if (opened == 2) { g_micThr.join(); return false; }
    return true;
}
void PcMicStop() { g_micStop = true; }
int PcMicState() { return g_micSt; }
std::string PcMicTake() { std::lock_guard<std::mutex> l(g_m); g_micSt = 0; if (g_micThr.joinable()) g_micThr.join(); return g_micRes; }

std::vector<PcWindow> PcListWindows() { std::vector<PcWindow> v; EnumWindows(EnumProc, (LPARAM)&v); return v; }
bool PcGrabStart(void* hwnd, const std::string& path) {
    if (g_state == 1) return false;
    if (g_thr.joinable()) g_thr.join();
    g_stop = false; g_state = 1;
    g_thr = std::thread(GrabLoop, (HWND)hwnd, path);
    return true;
}
void PcGrabStop() { g_stop = true; }
int PcGrabState() { return g_state; }
std::string PcGrabTake() { std::lock_guard<std::mutex> l(g_m); g_state = 0; if (g_thr.joinable()) g_thr.join(); return g_result; }

// ---- the net: a download into a file (https, redirects), at most maxBytes (blocking: worker threads)
bool PcHttpGet(const std::string& url, const std::string& path, long long maxBytes) {
    HINTERNET net = InternetOpenA("PinguusPocket/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!net) return false;
    DWORD to = 20000;
    InternetSetOptionA(net, INTERNET_OPTION_CONNECT_TIMEOUT, &to, sizeof(to));
    InternetSetOptionA(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &to, sizeof(to));
    HINTERNET h = InternetOpenUrlA(net, url.c_str(), "Accept: */*\r\n", (DWORD)-1, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_SECURE, 0);
    if (!h) h = InternetOpenUrlA(net, url.c_str(), "Accept: */*\r\n", (DWORD)-1, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_COOKIES, 0);
    bool ok = false;
    if (h) {
        DWORD code = 0, len = sizeof(code);
        HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &code, &len, nullptr);
        if (code == 200) {
            std::ofstream f(path, std::ios::binary);
            char buf[65536]; DWORD got = 0; long long total = 0;
            ok = (bool)f;
            while (ok && InternetReadFile(h, buf, sizeof(buf), &got) && got > 0) { total += got; if (total > maxBytes) { ok = false; break; } f.write(buf, got); }
            ok = ok && (bool)f && total > 0;
        }
        InternetCloseHandle(h);
    }
    InternetCloseHandle(net);
    if (!ok) std::remove(path.c_str());
    return ok;
}

// ---- run a program without a window (yt-dlp), its output line by line (blocking: a worker thread)
int PcRun(const std::string& cmdline, const std::function<void(const std::string&)>& onLine) {
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    int n = MultiByteToWideChar(CP_UTF8, 0, cmdline.c_str(), -1, nullptr, 0);
    std::wstring w(n, L'\0'); MultiByteToWideChar(CP_UTF8, 0, cmdline.c_str(), -1, &w[0], n);
    BOOL ok = CreateProcessW(nullptr, &w[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return -1; }
    std::string line; char buf[4096]; DWORD got = 0;
    while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0)
        for (DWORD i = 0; i < got; i++) { char c = buf[i]; if (c == '\n' || c == '\r') { if (!line.empty()) onLine(line); line.clear(); } else line += c; }
    if (!line.empty()) onLine(line);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    return (int)code;
}
