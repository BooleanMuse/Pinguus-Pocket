#include "Platform.h"
#include <chrono>
#include <cstring>

#if defined(_WIN32)
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
  #include <commdlg.h>
  #include <shellapi.h>
  #include <shobjidl.h>
#else
  #include <sys/stat.h>
  #include <sys/wait.h>
  #include <unistd.h>
  #include <csignal>
#endif

namespace plat {

double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::string Q(const std::string& s) {
    std::string r = "\"";
    for (char c : s) { if (c == '"') r += "\\\""; else r += c; }
    return r + "\"";
}

bool ReadFile(const std::string& path, std::string& out) {
    FILE* f = FOpen(path, "rb");
    if (!f) return false;
    long long n = FileSize(path);   // ftell is 32-bit on Windows
    out.resize((size_t)(n > 0 ? n : 0));
    size_t r = n > 0 ? fread(&out[0], 1, (size_t)n, f) : 0;
    fclose(f);
    out.resize(r);
    return true;
}

bool ReadFileRange(const std::string& path, long long offset, size_t n, std::string& out) {
    FILE* f = FOpen(path, "rb");
    if (!f) return false;
#if defined(_WIN32)
    bool ok = _fseeki64(f, offset, SEEK_SET) == 0;
#else
    bool ok = fseeko(f, (off_t)offset, SEEK_SET) == 0;
#endif
    out.resize(ok ? n : 0);
    size_t r = ok && n ? fread(&out[0], 1, n, f) : 0;
    fclose(f);
    out.resize(r);
    return ok;
}

bool WriteFile(const std::string& path, const std::string& data) {
    FILE* f = FOpen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    fclose(f);
    return ok;
}

#if defined(_WIN32)

static std::wstring W(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w((size_t)(n > 0 ? n - 1 : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}
static std::string U(const wchar_t* w) {
    if (!w || !*w) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    std::string s((size_t)(n > 0 ? n - 1 : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, NULL, NULL);
    return s;
}

static HANDLE OpenNul(SECURITY_ATTRIBUTES* sa, bool write) {
    return CreateFileW(L"NUL", write ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, sa, OPEN_EXISTING, 0, NULL);
}

int Run(const std::string& cmdline, std::string* output) {
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (output) {
        output->clear();
        if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    } else {
        wr = OpenNul(&sa, true);
    }
    HANDLE nul = OpenNul(&sa, false);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul; si.hStdOutput = wr; si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring line = W(cmdline);
    std::vector<wchar_t> buf(line.begin(), line.end()); buf.push_back(0);
    BOOL ok = CreateProcessW(NULL, buf.data(), NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(nul);
    CloseHandle(wr);
    if (!ok) { if (rd) CloseHandle(rd); return -1; }
    if (output) {
        char chunk[4096]; DWORD n = 0;
        while (::ReadFile(rd, chunk, sizeof(chunk), &n, NULL) && n > 0) output->append(chunk, n);
        CloseHandle(rd);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

struct Pipe { HANDLE proc = NULL, in = NULL; };

Pipe* OpenWritePipe(const std::string& cmdline, const std::string& logPath) {
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 20)) return nullptr;
    SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0);
    HANDLE log = CreateFileW(W(logPath).c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
    if (log == INVALID_HANDLE_VALUE) log = OpenNul(&sa, true);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = rd; si.hStdOutput = log; si.hStdError = log;
    PROCESS_INFORMATION pi{};
    std::wstring line = W(cmdline);
    std::vector<wchar_t> buf(line.begin(), line.end()); buf.push_back(0);
    BOOL ok = CreateProcessW(NULL, buf.data(), NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(rd); CloseHandle(log);
    if (!ok) { CloseHandle(wr); return nullptr; }
    CloseHandle(pi.hThread);
    Pipe* p = new Pipe; p->proc = pi.hProcess; p->in = wr;
    return p;
}

bool PipeWrite(Pipe* p, const void* data, size_t n) {
    const char* c = (const char*)data;
    while (n > 0) {
        DWORD w = 0;
        DWORD chunk = (DWORD)(n > (1u << 30) ? (1u << 30) : n);
        if (!::WriteFile(p->in, c, chunk, &w, NULL) || w == 0) return false;
        c += w; n -= w;
    }
    return true;
}

int PipeClose(Pipe* p, bool kill) {
    if (!p) return -1;
    CloseHandle(p->in);
    if (kill) TerminateProcess(p->proc, 1);
    WaitForSingleObject(p->proc, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(p->proc, &code);
    CloseHandle(p->proc);
    delete p;
    return (int)code;
}

struct RPipe { HANDLE proc = NULL, out = NULL; };

RPipe* OpenReadPipe(const std::string& cmdline) {
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 20)) return nullptr;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nulIn = OpenNul(&sa, false), nulErr = OpenNul(&sa, true);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nulIn; si.hStdOutput = wr; si.hStdError = nulErr;
    PROCESS_INFORMATION pi{};
    std::wstring line = W(cmdline);
    std::vector<wchar_t> buf(line.begin(), line.end()); buf.push_back(0);
    BOOL ok = CreateProcessW(NULL, buf.data(), NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr); CloseHandle(nulIn); CloseHandle(nulErr);
    if (!ok) { CloseHandle(rd); return nullptr; }
    CloseHandle(pi.hThread);
    RPipe* p = new RPipe; p->proc = pi.hProcess; p->out = rd;
    return p;
}
size_t RPipeRead(RPipe* p, void* buf, size_t n) {
    char* c = (char*)buf;
    size_t got = 0;
    while (got < n) {
        DWORD r = 0;
        if (!::ReadFile(p->out, c + got, (DWORD)std::min<size_t>(n - got, 1 << 24), &r, NULL) || r == 0) break;
        got += r;
    }
    return got;
}
void RPipeClose(RPipe* p) {
    if (!p) return;
    TerminateProcess(p->proc, 0);
    CloseHandle(p->out);
    WaitForSingleObject(p->proc, 2000);
    CloseHandle(p->proc);
    delete p;
}

static std::vector<wchar_t> Filter(const char* patterns) {
    std::wstring pats = W(patterns ? patterns : "");
    for (auto& c : pats) if (c == L' ') c = L';';
    std::vector<wchar_t> f;
    auto push = [&](const std::wstring& s) { f.insert(f.end(), s.begin(), s.end()); f.push_back(0); };
    if (!pats.empty()) { push(L"Archivos compatibles"); push(pats); }
    push(L"Todos los archivos"); push(L"*.*");
    f.push_back(0);
    return f;
}

bool OpenFileDialog(const char* title, const char* patterns, std::vector<std::string>& out, bool multi) {
    out.clear();
    std::vector<wchar_t> filter = Filter(patterns);
    std::wstring wt = W(title);
    std::vector<wchar_t> file(65536, 0);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter.data();
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = file.data();
    ofn.nMaxFile = (DWORD)file.size();
    ofn.lpstrTitle = wt.c_str();
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (multi ? OFN_ALLOWMULTISELECT : 0);
    if (!GetOpenFileNameW(&ofn)) return false;
    // Multiselección: "carpeta\0a.mp4\0b.mp4\0\0"; un solo archivo: "ruta\0\0"
    std::wstring first(file.data());
    const wchar_t* p = file.data() + first.size() + 1;
    if (!multi || *p == 0) { out.push_back(U(first.c_str())); return true; }
    while (*p) {
        std::wstring name(p);
        out.push_back(U((first + L"\\" + name).c_str()));
        p += name.size() + 1;
    }
    return !out.empty();
}

bool SaveFileDialog(const char* title, const char* defaultName, std::string& out) {
    std::string pat = "*.*";
    const char* dot = defaultName ? strrchr(defaultName, '.') : nullptr;
    if (dot && dot[1]) pat = std::string("*") + dot;
    std::vector<wchar_t> filter = Filter(pat.c_str());
    std::wstring wt = W(title), wn = W(defaultName ? defaultName : "");
    std::wstring ext = (dot && dot[1]) ? W(dot + 1) : std::wstring();
    std::vector<wchar_t> file(4096, 0);
    if (wn.size() < file.size()) memcpy(file.data(), wn.c_str(), (wn.size() + 1) * sizeof(wchar_t));
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter.data();
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = file.data();
    ofn.nMaxFile = (DWORD)file.size();
    ofn.lpstrTitle = wt.c_str();
    ofn.lpstrDefExt = ext.empty() ? NULL : ext.c_str();
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return false;
    out = U(file.data());
    return !out.empty();
}

FILE* FOpen(const std::string& path, const char* mode) {
    return _wfopen(W(path).c_str(), W(mode).c_str());
}

bool FolderDialog(const char* title, std::string& out) {
    bool ok = false;
    HRESULT hi = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog* d = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void**)&d))) {
        DWORD o = 0;
        d->GetOptions(&o);
        d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        std::wstring wt = W(title);
        d->SetTitle(wt.c_str());
        if (SUCCEEDED(d->Show(GetActiveWindow()))) {
            IShellItem* it = nullptr;
            if (SUCCEEDED(d->GetResult(&it))) {
                PWSTR p = nullptr;
                if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = U(p); CoTaskMemFree(p); ok = true; }
                it->Release();
            }
        }
        d->Release();
    }
    if (SUCCEEDED(hi)) CoUninitialize();
    return ok;
}

std::vector<std::string> ListFiles(const std::string& dir, int depth) {
    std::vector<std::string> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(W(dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        std::string full = dir + "\\" + U(n.c_str());
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (depth > 0) { auto sub = ListFiles(full, depth - 1); out.insert(out.end(), sub.begin(), sub.end()); } }
        else out.push_back(full);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}
bool Rename(const std::string& from, const std::string& to) {
    return MoveFileExW(W(from).c_str(), W(to).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
void Touch(const std::string& path) {
    HANDLE h = CreateFileW(W(path).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    SetFileTime(h, NULL, NULL, &ft);
    CloseHandle(h);
}
std::vector<FileInfo> ListFilesInfo(const std::string& dir) {
    std::vector<FileInfo> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(W(dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        FileInfo i;
        i.path = dir + "\\" + U(fd.cFileName);
        i.size = ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        i.mtime = ((long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        out.push_back(i);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}
bool Exists(const std::string& path) {
    DWORD a = GetFileAttributesW(W(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES;
}
long long FileSize(const std::string& path) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(W(path).c_str(), GetFileExInfoStandard, &d)) return -1;
    return ((long long)d.nFileSizeHigh << 32) | d.nFileSizeLow;
}
void MakeDirs(const std::string& path) {
    std::wstring w = W(path);
    for (size_t i = 1; i <= w.size(); i++) {
        if (i == w.size() || w[i] == L'\\' || w[i] == L'/') {
            std::wstring sub = w.substr(0, i);
            if (sub.size() > 2 || (sub.size() == 2 && sub[1] != L':')) CreateDirectoryW(sub.c_str(), NULL);
        }
    }
}
void Remove(const std::string& path) { DeleteFileW(W(path).c_str()); }
std::string ExeDir() {
    wchar_t b[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, b, MAX_PATH * 2);
    std::wstring s(b, n);
    size_t k = s.find_last_of(L"\\/");
    return U(s.substr(0, k + 1).c_str());
}
std::vector<std::string> Args(int, char**) {
    std::vector<std::string> out;
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!a) return out;
    for (int i = 1; i < n; i++) out.push_back(U(a[i]));
    LocalFree(a);
    return out;
}
void Reveal(const std::string& path) {
    std::wstring args = L"/select,\"" + W(path) + L"\"";
    ShellExecuteW(NULL, L"open", L"explorer.exe", args.c_str(), NULL, SW_SHOWNORMAL);
}

#else  // ---------------------------------------------------------- POSIX

int Run(const std::string& cmdline, std::string* output) {
    std::string cmd = cmdline + " 2>&1";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return -1;
    char buf[4096]; size_t n;
    if (output) output->clear();
    while ((n = fread(buf, 1, sizeof(buf), p)) > 0) if (output) output->append(buf, n);
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 127;
}
struct RPipe { FILE* f; };
RPipe* OpenReadPipe(const std::string& cmdline) { FILE* f = popen((cmdline + " 2>/dev/null").c_str(), "r"); return f ? new RPipe{ f } : nullptr; }
size_t RPipeRead(RPipe* p, void* buf, size_t n) { return fread(buf, 1, n, p->f); }
void RPipeClose(RPipe* p) { if (p) { pclose(p->f); delete p; } }
struct Pipe { FILE* f; };
Pipe* OpenWritePipe(const std::string& cmdline, const std::string& logPath) {
    std::string cmd = cmdline + " 2>" + Q(logPath);
    FILE* f = popen(cmd.c_str(), "w");
    if (!f) return nullptr;
    return new Pipe{ f };
}
bool PipeWrite(Pipe* p, const void* d, size_t n) { return fwrite(d, 1, n, p->f) == n; }
int PipeClose(Pipe* p, bool) { int st = pclose(p->f); delete p; return WIFEXITED(st) ? WEXITSTATUS(st) : 127; }
bool OpenFileDialog(const char* title, const char*, std::vector<std::string>& out, bool multi) {
    std::string o;
    std::string cmd = std::string("zenity --file-selection ") + (multi ? "--multiple --separator='\n' " : "") + "--title=" + Q(title);
    if (Run(cmd, &o) != 0) return false;
    out.clear(); size_t s = 0;
    while (s < o.size()) { size_t e = o.find('\n', s); if (e == std::string::npos) e = o.size(); if (e > s) out.push_back(o.substr(s, e - s)); s = e + 1; }
    return !out.empty();
}
bool SaveFileDialog(const char* title, const char* def, std::string& out) {
    std::string o;
    if (Run(std::string("zenity --file-selection --save --confirm-overwrite --filename=") + Q(def) + " --title=" + Q(title), &o) != 0) return false;
    while (!o.empty() && (o.back() == '\n' || o.back() == '\r')) o.pop_back();
    out = o; return !out.empty();
}
FILE* FOpen(const std::string& p, const char* m) { return fopen(p.c_str(), m); }
bool FolderDialog(const char* title, std::string& out) { std::string o; if (Run(std::string("zenity --file-selection --directory --title=") + Q(title), &o) != 0) return false; while (!o.empty() && (o.back() == '\n' || o.back() == '\r')) o.pop_back(); out = o; return !out.empty(); }
std::vector<std::string> ListFiles(const std::string& dir, int depth) { std::string o; std::vector<std::string> v; Run("find " + Q(dir) + " -maxdepth " + std::to_string(depth + 1) + " -type f", &o); size_t s = 0; while (s < o.size()) { size_t e = o.find('\n', s); if (e == std::string::npos) e = o.size(); if (e > s) v.push_back(o.substr(s, e - s)); s = e + 1; } return v; }
bool Rename(const std::string& a, const std::string& b) { return rename(a.c_str(), b.c_str()) == 0; }
void Touch(const std::string& p) { Run("touch " + Q(p)); }
std::vector<FileInfo> ListFilesInfo(const std::string& dir) {
    std::vector<FileInfo> v;
    for (auto& f : ListFiles(dir, 0)) { struct stat st; if (stat(f.c_str(), &st) == 0) v.push_back({ f, (long long)st.st_size, (long long)st.st_mtime }); }
    return v;
}
bool Exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }
long long FileSize(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 ? (long long)st.st_size : -1; }
void MakeDirs(const std::string& p) { Run("mkdir -p " + Q(p)); }
void Remove(const std::string& p) { unlink(p.c_str()); }
std::string ExeDir() { char b[4096]; ssize_t n = readlink("/proc/self/exe", b, sizeof(b) - 1); if (n <= 0) return "./"; b[n] = 0; std::string s(b); return s.substr(0, s.find_last_of('/') + 1); }
void Reveal(const std::string& p) { Run("xdg-open " + Q(p.substr(0, p.find_last_of('/')))); }
std::vector<std::string> Args(int argc, char** argv) { std::vector<std::string> o; for (int i = 1; i < argc; i++) o.push_back(argv[i]); return o; }

#endif

} // namespace plat
