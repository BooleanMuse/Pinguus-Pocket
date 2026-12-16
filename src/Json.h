// Json.h — JSON mínimo para guardar proyectos (.pmv) y leer la salida de ffprobe.
#pragma once
#include <string>
#include <vector>
#include <utility>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>

struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;

    Json() {}
    Json(bool v) : t(Bool), b(v) {}
    Json(int v) : t(Num), n(v) {}
    Json(double v) : t(Num), n(v) {}
    Json(float v) : t(Num), n(v) {}
    Json(const char* v) : t(Str), s(v) {}
    Json(const std::string& v) : t(Str), s(v) {}
    static Json array() { Json j; j.t = Arr; return j; }
    static Json object() { Json j; j.t = Obj; return j; }

    const Json* get(const char* k) const {
        if (t != Obj) return nullptr;
        for (auto& p : o) if (p.first == k) return &p.second;
        return nullptr;
    }
    const Json& operator[](const char* k) const { static Json nul; const Json* j = get(k); return j ? *j : nul; }
    Json& set(const char* k, const Json& v) { t = Obj; o.emplace_back(k, v); return o.back().second; }
    Json& push(const Json& v) { t = Arr; a.push_back(v); return a.back(); }

    double num(const char* k, double def = 0) const { const Json* j = get(k); return j && j->t == Num ? j->n : (j && j->t == Bool ? (j->b ? 1 : 0) : def); }
    int inum(const char* k, int def = 0) const { return (int)std::lround(num(k, def)); }
    bool boolean(const char* k, bool def = false) const { const Json* j = get(k); return j && j->t == Bool ? j->b : (j && j->t == Num ? j->n != 0 : def); }
    std::string str(const char* k, const std::string& def = "") const { const Json* j = get(k); return j && j->t == Str ? j->s : def; }
    size_t size() const { return t == Arr ? a.size() : t == Obj ? o.size() : 0; }

    // ------------------------------------------------------------ escribir
    void dump(std::string& out) const {
        char buf[64];
        switch (t) {
        case Null: out += "null"; break;
        case Bool: out += b ? "true" : "false"; break;
        case Num:
            if (std::isfinite(n) && n == std::floor(n) && std::fabs(n) < 1e15) snprintf(buf, sizeof(buf), "%.0f", n);
            else snprintf(buf, sizeof(buf), "%.6g", std::isfinite(n) ? n : 0.0);
            out += buf; break;
        case Str: quote(s, out); break;
        case Arr:
            out += '[';
            for (size_t i = 0; i < a.size(); i++) { if (i) out += ','; a[i].dump(out); }
            out += ']'; break;
        case Obj:
            out += '{';
            for (size_t i = 0; i < o.size(); i++) { if (i) out += ','; out += '\n'; quote(o[i].first, out); out += ':'; o[i].second.dump(out); }
            out += '}'; break;
        }
    }
    std::string dump() const { std::string s; dump(s); return s; }
    static void quote(const std::string& s, std::string& out) {
        out += '"';
        for (unsigned char c : s) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
            else out += (char)c;
        }
        out += '"';
    }

    // ------------------------------------------------------------ leer
    static Json parse(const std::string& src, bool* ok = nullptr) {
        const char* p = src.c_str();
        const char* e = p + src.size();
        Json j;
        bool good = parseVal(p, e, j);
        if (ok) *ok = good;
        return j;
    }
private:
    static void ws(const char*& p, const char* e) { while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
    static void utf8(unsigned cp, std::string& out) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 63)); out += (char)(0x80 | (cp & 63)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 63)); out += (char)(0x80 | ((cp >> 6) & 63)); out += (char)(0x80 | (cp & 63)); }
    }
    static bool parseStr(const char*& p, const char* e, std::string& out) {
        if (p >= e || *p != '"') return false;
        p++;
        while (p < e && *p != '"') {
            if (*p == '\\' && p + 1 < e) {
                p++;
                char c = *p++;
                if (c == 'n') out += '\n'; else if (c == 't') out += '\t'; else if (c == 'r') out += '\r';
                else if (c == 'b') out += '\b'; else if (c == 'f') out += '\f';
                else if (c == 'u' && p + 4 <= e) {
                    unsigned cp = (unsigned)strtoul(std::string(p, 4).c_str(), nullptr, 16); p += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= e && p[0] == '\\' && p[1] == 'u') {
                        unsigned lo = (unsigned)strtoul(std::string(p + 2, 4).c_str(), nullptr, 16);
                        p += 6; cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8(cp, out);
                } else out += c;
            } else out += *p++;
        }
        if (p >= e) return false;
        p++;
        return true;
    }
    static bool parseVal(const char*& p, const char* e, Json& j) {
        ws(p, e);
        if (p >= e) return false;
        if (*p == '{') {
            j.t = Obj; p++; ws(p, e);
            if (p < e && *p == '}') { p++; return true; }
            while (p < e) {
                ws(p, e);
                std::string k;
                if (!parseStr(p, e, k)) return false;
                ws(p, e);
                if (p >= e || *p != ':') return false;
                p++;
                j.o.emplace_back(k, Json());
                if (!parseVal(p, e, j.o.back().second)) return false;
                ws(p, e);
                if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == '}') { p++; return true; }
                return false;
            }
            return false;
        }
        if (*p == '[') {
            j.t = Arr; p++; ws(p, e);
            if (p < e && *p == ']') { p++; return true; }
            while (p < e) {
                j.a.emplace_back();
                if (!parseVal(p, e, j.a.back())) return false;
                ws(p, e);
                if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == ']') { p++; return true; }
                return false;
            }
            return false;
        }
        if (*p == '"') { j.t = Str; return parseStr(p, e, j.s); }
        if (!strncmp(p, "true", 4)) { j.t = Bool; j.b = true; p += 4; return true; }
        if (!strncmp(p, "false", 5)) { j.t = Bool; j.b = false; p += 5; return true; }
        if (!strncmp(p, "null", 4)) { j.t = Null; p += 4; return true; }
        char* end = nullptr;
        j.n = strtod(p, &end);
        if (end == p) return false;
        j.t = Num; p = end;
        return true;
    }
};
