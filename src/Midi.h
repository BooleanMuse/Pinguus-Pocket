// Midi.h — Standard MIDI File reader, tempo map and bar grid.
#pragma once
#include <string>
#include <vector>
#include <map>
#include <cstdint>
#include <cmath>
#include <algorithm>

struct MidiNote { double t = 0, d = 0; int n = 60, v = 100; };
struct TempoSeg { double tick = 0, sec = 0, uspq = 500000; };
struct TimeSig { double tick = 0; int num = 4, den = 4; };

struct MidiTrackData {
    std::string name;
    int channel = 0, program = 0;
    bool isDrum = false;
    std::vector<MidiNote> notes;
};

struct MidiFile {
    int ppq = 480;
    std::vector<TempoSeg> tempo;
    std::vector<TimeSig> sigs;
    std::vector<MidiTrackData> tracks;
    double duration = 0;
};

static const char* kGM[128] = {
    "Acoustic Grand Piano", "Bright Piano", "Electric Grand", "Honky-tonk", "Electric Piano 1", "Electric Piano 2", "Harpsichord", "Clavinet",
    "Celesta", "Glockenspiel", "Music Box", "Vibraphone", "Marimba", "Xylophone", "Tubular Bells", "Dulcimer",
    "Drawbar Organ", "Percussive Organ", "Rock Organ", "Church Organ", "Reed Organ", "Accordion", "Harmonica", "Bandoneon",
    "Nylon Guitar", "Steel Guitar", "Jazz Guitar", "Clean Guitar", "Muted Guitar", "Overdrive Guitar", "Distortion Guitar", "Guitar Harmonics",
    "Acoustic Bass", "Finger Bass", "Pick Bass", "Fretless Bass", "Slap Bass 1", "Slap Bass 2", "Synth Bass 1", "Synth Bass 2",
    "Violin", "Viola", "Cello", "Contrabass", "Tremolo Strings", "Pizzicato Strings", "Harp", "Timpani",
    "Strings", "Slow Strings", "Synth Strings 1", "Synth Strings 2", "Choir Aahs", "Voice Oohs", "Synth Voice", "Orchestra Hit",
    "Trumpet", "Trombone", "Tuba", "Muted Trumpet", "French Horn", "Brass Section", "Synth Brass 1", "Synth Brass 2",
    "Soprano Sax", "Alto Sax", "Tenor Sax", "Baritone Sax", "Oboe", "English Horn", "Bassoon", "Clarinet",
    "Piccolo", "Flute", "Recorder", "Pan Flute", "Blown Bottle", "Shakuhachi", "Whistle", "Ocarina",
    "Square Lead", "Saw Lead", "Calliope Lead", "Chiff Lead", "Charang", "Voice Lead", "Fifths Lead", "Bass Lead",
    "New Age Pad", "Warm Pad", "Polysynth", "Choir Pad", "Bowed Pad", "Metallic Pad", "Halo Pad", "Sweep Pad",
    "Rain FX", "Soundtrack FX", "Crystal FX", "Atmosphere FX", "Brightness FX", "Goblins FX", "Echoes FX", "Sci-fi FX",
    "Sitar", "Banjo", "Shamisen", "Koto", "Kalimba", "Bagpipe", "Fiddle", "Shanai",
    "Tinkle Bell", "Agogo", "Steel Drums", "Woodblock", "Taiko Drum", "Melodic Tom", "Synth Drum", "Reverse Cymbal",
    "Guitar Fret Noise", "Breath Noise", "Seashore", "Bird Tweet", "Telephone", "Helicopter", "Applause", "Gunshot",
};

static const char* DrumName(int n) {
    switch (n) {
    case 35: return "Acoustic Kick"; case 36: return "Kick"; case 37: return "Side Stick"; case 38: return "Snare";
    case 39: return "Clap"; case 40: return "Electric Snare"; case 41: return "Low Tom"; case 42: return "Closed Hi-hat";
    case 43: return "Low Tom 2"; case 44: return "Pedal Hi-hat"; case 45: return "Mid-Low Tom"; case 46: return "Open Hi-hat";
    case 47: return "Mid Tom"; case 48: return "Mid-High Tom"; case 49: return "Crash"; case 50: return "High Tom";
    case 51: return "Ride"; case 52: return "China"; case 53: return "Ride Bell"; case 54: return "Tambourine";
    case 55: return "Splash"; case 56: return "Cowbell"; case 57: return "Crash 2"; case 59: return "Ride 2";
    case 60: return "High Bongo"; case 61: return "Low Bongo"; case 62: return "Muted Conga"; case 63: return "High Conga";
    case 64: return "Low Conga"; case 69: return "Cabasa"; case 70: return "Maracas"; case 75: return "Claves";
    case 76: return "High Woodblock"; case 77: return "Low Woodblock"; case 81: return "Triangle";
    default: return nullptr;
    }
}

static inline std::string NoteName(int n) {
    static const char* N[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return std::string(N[((n % 12) + 12) % 12]) + std::to_string((int)std::floor(n / 12.0) - 1);
}

static inline double TickToSec(const std::vector<TempoSeg>& m, int ppq, double tick) {
    const TempoSeg* s = &m[0];
    for (size_t i = 1; i < m.size() && m[i].tick <= tick; i++) s = &m[i];
    return s->sec + (tick - s->tick) * s->uspq / 1e6 / ppq;
}
static inline double SecToTick(const std::vector<TempoSeg>& m, int ppq, double sec) {
    const TempoSeg* s = &m[0];
    for (size_t i = 1; i < m.size() && m[i].sec <= sec; i++) s = &m[i];
    return s->tick + (sec - s->sec) * 1e6 * ppq / s->uspq;
}

// Returns false and fills err if the file is not MIDI.
static bool ParseMidi(const std::string& data, MidiFile& out, std::string& err) {
    const uint8_t* d = (const uint8_t*)data.data();
    size_t len = data.size(), p = 0;
    auto need = [&](size_t n) { return p + n <= len; };
    auto u8 = [&]() -> unsigned { return p < len ? d[p++] : 0; };
    auto u16 = [&]() -> unsigned { unsigned v = (u8() << 8); v |= u8(); return v; };
    auto u32 = [&]() -> unsigned { unsigned v = u16() << 16; v |= u16(); return v; };
    auto vlq = [&]() -> unsigned { unsigned v = 0, b; int k = 0; do { b = u8(); v = (v << 7) | (b & 0x7f); } while ((b & 0x80) && ++k < 5); return v; };
    auto id4 = [&]() -> std::string { if (!need(4)) { p = len; return ""; } std::string s((const char*)d + p, 4); p += 4; return s; };

    std::string first = id4();
    if (first == "RIFF") {
        p = 12;
        while (need(8)) {
            std::string id = id4();
            unsigned l = d[p] | (d[p + 1] << 8) | (d[p + 2] << 16) | ((unsigned)d[p + 3] << 24); p += 4;
            if (id == "data") break;
            p += l + (l & 1);
        }
        first = id4();
    }
    if (first != "MThd") { err = "Not a valid MIDI file"; return false; }
    unsigned hl = u32(); size_t hs = p;
    u16(); unsigned ntrk = u16(), div = u16();
    p = hs + hl;
    int ppq = (int)div;
    double smpte = 0;
    if (div & 0x8000) { int fps = 256 - (int)(div >> 8); smpte = fps * (div & 0xff); ppq = 480; }
    if (ppq <= 0) ppq = 480;

    struct Raw { unsigned tick; unsigned type, ch, a1, a2; };
    struct RawTrack { std::string name; std::vector<Raw> ev; };
    std::vector<RawTrack> raw;
    std::vector<std::pair<double, double>> tempos;   // tick, uspq
    std::vector<TimeSig> sigs;

    for (unsigned t = 0; t < ntrk && need(8); t++) {
        std::string id = id4();
        unsigned l = u32();
        if (id != "MTrk") { p += l; t--; continue; }
        size_t end = std::min(len, p + l);
        unsigned tick = 0, status = 0;
        RawTrack rt;
        while (p < end) {
            tick += vlq();
            if (p >= end) break;
            unsigned b = d[p];
            if (b & 0x80) { p++; if (b < 0xF0) status = b; } else b = status;
            if (b == 0xFF) {
                unsigned type = u8(), ml = vlq();
                if (p + ml > end) { p = end; break; }
                if (type == 0x51 && ml == 3) tempos.push_back({ (double)tick, (double)((d[p] << 16) | (d[p + 1] << 8) | d[p + 2]) });
                else if (type == 0x58 && ml >= 2) sigs.push_back({ (double)tick, (int)d[p], 1 << d[p + 1] });
                else if (type == 0x03 && rt.name.empty()) {
                    std::string s((const char*)d + p, ml);
                    s.erase(std::remove(s.begin(), s.end(), '\0'), s.end());
                    while (!s.empty() && (s.back() == ' ')) s.pop_back();
                    rt.name = s;
                }
                p += ml;
                if (type == 0x2F) break;
            } else if (b == 0xF0 || b == 0xF7) {
                p += vlq();
            } else if (b & 0x80) {
                unsigned type = b & 0xF0, ch = b & 0x0F;
                unsigned a1 = u8();
                unsigned a2 = (type == 0xC0 || type == 0xD0) ? 0 : u8();
                rt.ev.push_back({ tick, type, ch, a1, a2 });
            } else { p++; }
        }
        p = end;
        raw.push_back(std::move(rt));
    }

    // mapa de tempo
    std::sort(tempos.begin(), tempos.end(), [](auto& a, auto& b) { return a.first < b.first; });
    out = MidiFile();
    out.ppq = ppq;
    if (tempos.empty() || tempos[0].first > 0) tempos.insert(tempos.begin(), { 0.0, 500000.0 });
    for (auto& tp : tempos) {
        if (!out.tempo.empty() && out.tempo.back().tick == tp.first) { out.tempo.back().uspq = tp.second; continue; }
        TempoSeg s; s.tick = tp.first; s.uspq = tp.second;
        if (!out.tempo.empty()) { auto& pv = out.tempo.back(); s.sec = pv.sec + (s.tick - pv.tick) * pv.uspq / 1e6 / ppq; }
        out.tempo.push_back(s);
    }
    if (smpte > 0) { out.tempo.clear(); out.tempo.push_back({ 0, 0, 1e6 * 480 / smpte }); }
    std::sort(sigs.begin(), sigs.end(), [](auto& a, auto& b) { return a.tick < b.tick; });
    out.sigs = sigs.empty() ? std::vector<TimeSig>{ TimeSig() } : sigs;

    auto toSec = [&](double tick) { return TickToSec(out.tempo, ppq, tick); };

    // agrupar por pista + canal
    std::map<std::pair<int, int>, MidiTrackData> groups;
    std::vector<std::pair<int, int>> order;
    for (size_t ti = 0; ti < raw.size(); ti++) {
        auto& rt = raw[ti];
        int programs[16] = { 0 };
        struct Open { unsigned tick; int n, v; };
        std::map<int, std::vector<Open>> open;
        auto close = [&](int ch, int n, unsigned tick) {
            auto it = open.find(ch * 128 + n);
            if (it == open.end() || it->second.empty()) return;
            Open o = it->second.front(); it->second.erase(it->second.begin());
            auto& g = groups[{ (int)ti, ch }];
            double t0 = toSec(o.tick), t1 = toSec(std::max(tick, o.tick + 1));
            g.notes.push_back({ t0, t1 - t0, o.n, o.v });
            out.duration = std::max(out.duration, t1);
        };
        for (auto& e : rt.ev) {
            if (e.type == 0xC0) { programs[e.ch] = (int)e.a1; continue; }
            if (e.type == 0x90 && e.a2 > 0) {
                auto key = std::make_pair((int)ti, (int)e.ch);
                if (!groups.count(key)) {
                    MidiTrackData g; g.name = rt.name; g.channel = (int)e.ch; g.program = programs[e.ch]; g.isDrum = e.ch == 9;
                    groups[key] = g; order.push_back(key);
                }
                open[e.ch * 128 + e.a1].push_back({ e.tick, (int)e.a1, (int)e.a2 });
            } else if (e.type == 0x80 || (e.type == 0x90 && e.a2 == 0)) {
                close((int)e.ch, (int)e.a1, e.tick);
            }
        }
        unsigned lastTick = rt.ev.empty() ? 0 : rt.ev.back().tick;
        for (auto& kv : open) while (!kv.second.empty()) close(kv.first / 128, kv.first % 128, lastTick);
    }
    std::map<std::string, int> seen;
    for (auto& key : order) {
        auto& g = groups[key];
        if (g.notes.empty()) continue;
        std::sort(g.notes.begin(), g.notes.end(), [](const MidiNote& a, const MidiNote& b) { return a.t < b.t || (a.t == b.t && a.n < b.n); });
        std::string inst = g.isDrum ? "Drums" : kGM[g.program & 127];
        std::string low = g.name;
        for (auto& c : low) c = (char)tolower((unsigned char)c);
        bool generic = low.empty() || low.rfind("track", 0) == 0 || low.rfind("pista", 0) == 0 || low.rfind("untitled", 0) == 0;
        if (generic) g.name = inst;
        int k = ++seen[g.name];
        if (k > 1) g.name += " " + std::to_string(k);
        out.tracks.push_back(g);
    }
    if (out.tracks.empty()) { err = "The MIDI file has no notes"; return false; }
    return true;
}
