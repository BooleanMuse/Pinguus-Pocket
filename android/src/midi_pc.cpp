// midi_pc.cpp — MIDI on Windows (winmm) for Pinguus Pocket: every input is opened
// (notes, clock and SysEx go to MidiIoReceive in pads.cpp); the output is the
// EP-133 K.O. II when it is plugged in (else nothing: no clock to a random synth).
// Devices plugged in later are found by PcMidiPoll.
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOUSER
#include <windows.h>
#include <mmsystem.h>
#include <string>
#include <vector>
#include <mutex>
#include <cstdint>

extern "C" void MidiIoReceive(const uint8_t* b, int n);

namespace {
struct InPort { HMIDIIN h = nullptr; std::vector<MIDIHDR> hdr; std::vector<std::vector<char>> buf; };
std::vector<InPort*> g_ins;
HMIDIOUT g_out = nullptr;
std::string g_outName;
std::mutex g_outM, g_doneM;
std::vector<std::pair<HMIDIIN, MIDIHDR*>> g_done;   // SysEx buffers to give back to winmm (not from the callback)
UINT g_lastIn = 0xFFFF, g_lastOut = 0xFFFF;
DWORD g_lastScan = 0;
std::string g_openLog;   // why a port did not open (MMSYSERR_ALLOCATED = another program has it)

std::string Utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}
bool IsKo(const std::string& n) { return n.find("EP-133") != std::string::npos || n.find("EP133") != std::string::npos || n.find("K.O.") != std::string::npos; }

void CALLBACK InProc(HMIDIIN h, UINT msg, DWORD_PTR, DWORD_PTR p1, DWORD_PTR) {
    if (msg == MIM_DATA) {
        uint8_t b[3] = { (uint8_t)(p1 & 0xFF), (uint8_t)((p1 >> 8) & 0x7F), (uint8_t)((p1 >> 16) & 0x7F) };
        int n = 3; uint8_t st = b[0];
        if (st >= 0xF8 || st == 0xF6) n = 1;
        else if ((st & 0xF0) == 0xC0 || (st & 0xF0) == 0xD0 || st == 0xF1 || st == 0xF3) n = 2;
        MidiIoReceive(b, n);
    } else if (msg == MIM_LONGDATA) {
        MIDIHDR* hd = (MIDIHDR*)p1;
        if (hd->dwBytesRecorded) MidiIoReceive((const uint8_t*)hd->lpData, (int)hd->dwBytesRecorded);
        std::lock_guard<std::mutex> l(g_doneM);
        g_done.push_back({ h, hd });
    }
}

void CloseAll() {
    for (InPort* p : g_ins) {
        midiInStop(p->h); midiInReset(p->h);
        for (auto& hd : p->hdr) midiInUnprepareHeader(p->h, &hd, sizeof(MIDIHDR));
        midiInClose(p->h);
        delete p;
    }
    g_ins.clear();
    { std::lock_guard<std::mutex> l(g_doneM); g_done.clear(); }
    std::lock_guard<std::mutex> l(g_outM);
    if (g_out) { midiOutReset(g_out); midiOutClose(g_out); g_out = nullptr; }
    g_outName.clear();
}

void OpenAll() {
    CloseAll();
    g_openLog.clear();
    UINT ni = midiInGetNumDevs(), no = midiOutGetNumDevs();
    g_lastIn = ni; g_lastOut = no;
    for (UINT i = 0; i < ni; i++) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
        InPort* p = new InPort();
        MMRESULT er = midiInOpen(&p->h, i, (DWORD_PTR)InProc, 0, CALLBACK_FUNCTION);
        if (er != MMSYSERR_NOERROR) { g_openLog += "in " + std::to_string(i) + " not opened, error " + std::to_string(er) + (er == MMSYSERR_ALLOCATED ? " (another program has it)" : "") + "; "; delete p; continue; }
        p->buf.assign(8, std::vector<char>(16384));
        p->hdr.assign(8, MIDIHDR{});
        for (int k = 0; k < 8; k++) {
            p->hdr[k].lpData = p->buf[k].data(); p->hdr[k].dwBufferLength = (DWORD)p->buf[k].size();
            midiInPrepareHeader(p->h, &p->hdr[k], sizeof(MIDIHDR));
            midiInAddBuffer(p->h, &p->hdr[k], sizeof(MIDIHDR));
        }
        midiInStart(p->h);
        g_ins.push_back(p);
    }
    for (UINT i = 0; i < no; i++) {
        MIDIOUTCAPSW caps{};
        if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
        std::string name = Utf8(caps.szPname);
        if (!IsKo(name)) continue;
        std::lock_guard<std::mutex> l(g_outM);
        MMRESULT er = midiOutOpen(&g_out, i, 0, 0, CALLBACK_NULL);
        if (er == MMSYSERR_NOERROR) { g_outName = name; break; }
        g_openLog += "out " + std::to_string(i) + " not opened, error " + std::to_string(er) + (er == MMSYSERR_ALLOCATED ? " (another program has it)" : "") + "; ";
        g_out = nullptr;
    }
}
}  // namespace

void PcMidiStart() { OpenAll(); g_lastScan = GetTickCount(); }

void PcMidiPoll() {
    {   // give the SysEx buffers back
        std::vector<std::pair<HMIDIIN, MIDIHDR*>> d;
        { std::lock_guard<std::mutex> l(g_doneM); d.swap(g_done); }
        for (auto& x : d) { x.second->dwBytesRecorded = 0; midiInAddBuffer(x.first, x.second, sizeof(MIDIHDR)); }
    }
    DWORD now = GetTickCount();
    if (now - g_lastScan > 2000) {   // a device plugged in or out
        g_lastScan = now;
        if (midiInGetNumDevs() != g_lastIn || midiOutGetNumDevs() != g_lastOut) OpenAll();
    }
}

std::string PcMidiList() {   // every port, for the probe log
    std::string o;
    for (UINT i = 0; i < midiInGetNumDevs(); i++) { MIDIINCAPSW c{}; if (midiInGetDevCapsW(i, &c, sizeof(c)) == MMSYSERR_NOERROR) o += "in " + std::to_string(i) + ": " + Utf8(c.szPname) + "\n"; }
    for (UINT i = 0; i < midiOutGetNumDevs(); i++) { MIDIOUTCAPSW c{}; if (midiOutGetDevCapsW(i, &c, sizeof(c)) == MMSYSERR_NOERROR) o += "out " + std::to_string(i) + ": " + Utf8(c.szPname) + "\n"; }
    o += "inputs opened: " + std::to_string(g_ins.size()) + "\n" + g_openLog + "\n";
    return o;
}
void PcMidiStop() { CloseAll(); }
std::string PcMidiName() { std::lock_guard<std::mutex> l(g_outM); return g_outName; }

bool PcMidiSend(const uint8_t* d, int n) {
    std::lock_guard<std::mutex> l(g_outM);
    if (!g_out || n <= 0) return false;
    if (d[0] != 0xF0 && n <= 3) {
        DWORD m = d[0] | (n > 1 ? d[1] << 8 : 0) | (n > 2 ? d[2] << 16 : 0);
        return midiOutShortMsg(g_out, m) == MMSYSERR_NOERROR;
    }
    std::vector<char> buf((const char*)d, (const char*)d + n);
    MIDIHDR hd{};
    hd.lpData = buf.data(); hd.dwBufferLength = (DWORD)n; hd.dwBytesRecorded = (DWORD)n;
    if (midiOutPrepareHeader(g_out, &hd, sizeof(hd)) != MMSYSERR_NOERROR) return false;
    bool ok = midiOutLongMsg(g_out, &hd, sizeof(hd)) == MMSYSERR_NOERROR;
    DWORD t0 = GetTickCount();
    while (ok && !(hd.dwFlags & MHDR_DONE) && GetTickCount() - t0 < 2000) Sleep(0);
    while (midiOutUnprepareHeader(g_out, &hd, sizeof(hd)) == MIDIERR_STILLPLAYING && GetTickCount() - t0 < 3000) Sleep(1);
    return ok;
}
