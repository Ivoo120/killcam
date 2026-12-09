#include "common.h"

#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <mutex>

int64_t now100() {
    static const int64_t freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart / freq * kSecond + c.QuadPart % freq * kSecond / freq;
}

std::string narrow(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring o(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n);
    return o;
}

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

static std::mutex gLogLock;
static FILE* gLog = nullptr;
static std::wstring gLogPath;

void logOpen(const std::wstring& path) {
    gLogPath = path;
    // Start over when it grows past 1 MB: it only has to explain the last few days.
    WIN32_FILE_ATTRIBUTE_DATA a;
    bool big = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) && a.nFileSizeLow > (1 << 20);
    gLog = _wfopen(path.c_str(), big ? L"wb" : L"ab");
}

void logLine(const char* fmt, ...) {
    std::lock_guard<std::mutex> l(gLogLock);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char head[40], body[1500];
    snprintf(head, sizeof head, "%04d-%02d-%02d %02d:%02d:%02d.%03d  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list v;
    va_start(v, fmt);
    vsnprintf(body, sizeof body, fmt, v);
    va_end(v);
    if (gLog) {
        fprintf(gLog, "%s%s\r\n", head, body);
        fflush(gLog);
    }
    if (GetEnvironmentVariableW(L"KILLCAM_CONSOLE", nullptr, 0)) {
        fprintf(stderr, "%s%s\n", head, body);
        fflush(stderr);
    }
}

std::wstring logPath() { return gLogPath; }

static std::wstring known(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)) && p) s = p;
    CoTaskMemFree(p);
    return s;
}

static bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring dataFolder() {
    std::wstring d = known(FOLDERID_RoamingAppData) + L"\\Killcam";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

// The program was called Recién until version 0.2. Its folder of clips keeps everything and changes name.
std::wstring clipsFolder() {
    static const std::wstring dir = [] {
        std::wstring v = known(FOLDERID_Videos), d = v + L"\\Killcam", old = v + L"\\Recién";
        if (!exists(d) && exists(old) && !MoveFileExW(old.c_str(), d.c_str(), 0)) {
            logLine("the old clips folder could not be renamed: %lu", GetLastError());
            return old;
        }
        CreateDirectoryW(d.c_str(), nullptr);
        return d;
    }();
    return dir;
}

std::wstring layerFile(int id) {
    std::wstring d = dataFolder() + L"\\capas";
    CreateDirectoryW(d.c_str(), nullptr);
    return d + L"\\" + std::to_wstring(id) + L".bgra";
}

std::wstring exeKey(const std::wstring& path) {
    size_t s = path.find_last_of(L"\\/");
    std::wstring e = lower(s == std::wstring::npos ? path : path.substr(s + 1));
    for (const wchar_t* d : {L"discordptb.exe", L"discordcanary.exe", L"vesktop.exe", L"vivocord.exe"}) if (e == d) return L"discord.exe";
    if (e.find(L"gtaprocess") != std::wstring::npos) return e.substr(0, e.find(L'_')) + L"_gtaprocess.exe";
    return e;
}

void efficient(bool on) {
    struct { ULONG version, control, state; } p{1, 0x1, on ? 0x1u : 0u};  // EXECUTION_SPEED
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static auto f = (Fn)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation");
    if (f) f(GetCurrentProcess(), 4, &p, sizeof p);
}

int Settings::autoMbps() const {
    double base = height == 0 ? 25 : height <= 720 ? 10 : height <= 1080 ? 20 : height <= 1440 ? 35 : 60;
    double f = fps <= 30 ? .7 : fps <= 60 ? 1 : fps <= 120 ? 1.5 : fps <= 144 ? 1.7 : 2.1;
    return (int)std::lround(base * f * (codec == 1 ? .7 : 1));  // H.265 needs less for the same picture
}

int Settings::bitrate() const {
    int m = mbps > 0 ? mbps : autoMbps();
    if (rate == 2 && mbps <= 0) m = m * 2;  // constant quality: the cap sits well above the usual
    return m * 1'000'000;
}

int Settings::newId() const {
    int n = 0;
    for (auto& s : sources) n = std::max(n, s.id);
    return n + 1;
}

Source* Settings::find(int id) {
    for (auto& s : sources) if (s.id == id) return &s;
    return nullptr;
}

static std::wstring iniPath() { return dataFolder() + L"\\ajustes.ini"; }

void Settings::defaults(bool game, bool voice, bool mic) {
    auto add = [&](Source::Kind k, const wchar_t* name, const wchar_t* what, bool on) {
        Source s;
        s.id = newId();
        s.kind = k;
        s.name = name;
        s.what = what;
        s.on = on;
        sources.push_back(s);
    };
    add(Source::Auto, L"Cualquier juego", L"", true);
    add(Source::GameSound, L"Juego", L"", game);
    add(Source::AppSound, L"Discord", L"discord.exe", voice);
    add(Source::Mic, L"Micrófono", L"", mic);
}

void Settings::load() {
    std::wstring f = iniPath(), old = known(FOLDERID_RoamingAppData) + L"\\Recien\\ajustes.ini";
    if (exists(f)) read(f, L"Killcam");
    else if (exists(old)) {
        read(old, L"Recien");
        save();
    } else read(f, L"Killcam");
}

void Settings::read(const std::wstring& f, const wchar_t* section) {
    auto num = [&](const wchar_t* k, int d) { return (int)GetPrivateProfileIntW(section, k, d, f.c_str()); };
    auto oneOf = [](int v, std::initializer_list<int> ok, int d) { for (int o : ok) if (o == v) return v; return d; };
    seconds = oneOf(num(L"segundos", seconds), {15, 30, 60, 120}, 30);
    height = oneOf(num(L"calidad", height), {720, 1080, 1440, 2160, 0}, 1080);
    fps = oneOf(num(L"fps", fps), {30, 60, 120, 144, 240}, 60);
    mbps = std::clamp(num(L"bitrate_mbps", mbps), 0, 300);
    rate = std::clamp(num(L"control", rate), 0, 2);
    cq = std::clamp(num(L"calidad_constante", cq), 10, 40);
    preset = std::clamp(num(L"preset", preset), 0, 2);
    codec = std::clamp(num(L"formato", codec), 0, 1);
    encoder = std::clamp(num(L"codificador", encoder), 0, 3);
    audioKbps = oneOf(num(L"audio_kbps", audioKbps), {128, 160, 192, 256, 320}, 192);
    beep = num(L"sonido", beep);
    stretch = num(L"estirar_16_9", stretch);
    hide = num(L"cerrar_al_jugar", hide);
    blurFps = oneOf(num(L"blur_fps", blurFps), {30, 60, 120}, 60);
    blurAmount = oneOf(num(L"blur_cantidad", blurAmount), {50, 100, 150, 200}, 100);
    blurInterpolate = num(L"blur_interpolar", blurInterpolate);
    key = num(L"tecla", key);
    mods = num(L"tecla_mods", mods);
    firstRun = num(L"primera_vez", firstRun);
    wchar_t t[128];
    GetPrivateProfileStringW(section, L"ventana", L"", t, 128, f.c_str());
    window = t;
    GetPrivateProfileStringW(section, L"visita", L"0", t, 128, f.c_str());
    lastVisit = wcstoull(t, nullptr, 10);

    std::vector<wchar_t> buf(32768);
    auto lines = [&](const wchar_t* sec) {
        std::vector<std::pair<std::wstring, std::wstring>> o;
        DWORD n = GetPrivateProfileSectionW(sec, buf.data(), (DWORD)buf.size(), f.c_str());
        for (const wchar_t* p = buf.data(); p < buf.data() + n && *p; p += wcslen(p) + 1) {
            std::wstring line = p;
            size_t eq = line.find(L'=');
            if (eq != std::wstring::npos) o.emplace_back(line.substr(0, eq), line.substr(eq + 1));
        }
        return o;
    };
    sources.clear();
    never.clear();
    for (auto& [k, v] : lines(L"Fuentes")) {
        std::vector<std::wstring> p(1);
        for (wchar_t c : v) if (c == L'|') p.emplace_back(); else p.back() += c;
        if (p.size() < 10) continue;
        auto real = [&](int i, float lo, float hi) { return std::clamp((float)_wtoi(p[i].c_str()) / 10000.f, lo, hi); };
        Source s;
        s.id = _wtoi(p[0].c_str());
        int kind = _wtoi(p[1].c_str());
        if (s.id <= 0 || find(s.id) || kind < 0 || kind >= Source::KindCount) continue;
        s.kind = (Source::Kind)kind;
        s.on = p[2] != L"0";
        s.volume = real(3, 0, 1.5f);
        s.x = real(4, -1, 1);
        s.y = real(5, -1, 1);
        s.w = real(6, .01f, 2);
        s.opacity = real(7, .05f, 1);
        s.what = p[8];
        s.name = p[9];
        sources.push_back(s);
    }
    for (auto& [k, v] : lines(L"Nunca")) never.push_back(k);
    if (num(L"fuentes", 0)) return;
    // Settings written by 0.2 or earlier: three switches and a list of programs.
    defaults(num(L"audio_juego", 1), num(L"audio_discord", 1), num(L"audio_microfono", 1));
    for (auto& [exe, v] : lines(L"Apps")) {
        if (v != L"si") {
            never.push_back(exeKey(exe));
            continue;
        }
        Source s;
        s.id = newId();
        s.kind = Source::App;
        s.what = s.name = exe;
        sources.insert(sources.begin(), s);
    }
}

void Settings::save() const {
    std::wstring f = iniPath();
    if (!exists(f)) {  // Windows only keeps every alphabet in these files if they begin with this mark
        HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        DWORD n;
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, "\xFF\xFE", 2, &n, nullptr);
            CloseHandle(h);
        }
    }
    auto text = [&](const wchar_t* k, const std::wstring& v) { WritePrivateProfileStringW(L"Killcam", k, v.c_str(), f.c_str()); };
    auto num = [&](const wchar_t* k, int v) { text(k, std::to_wstring(v)); };
    num(L"segundos", seconds);
    num(L"calidad", height);
    num(L"fps", fps);
    num(L"bitrate_mbps", mbps);
    num(L"control", rate);
    num(L"calidad_constante", cq);
    num(L"preset", preset);
    num(L"formato", codec);
    num(L"codificador", encoder);
    num(L"audio_kbps", audioKbps);
    num(L"sonido", beep);
    num(L"estirar_16_9", stretch);
    num(L"cerrar_al_jugar", hide);
    num(L"blur_fps", blurFps);
    num(L"blur_cantidad", blurAmount);
    num(L"blur_interpolar", blurInterpolate);
    num(L"tecla", key);
    num(L"tecla_mods", mods);
    num(L"primera_vez", firstRun);
    num(L"fuentes", 1);
    text(L"ventana", window);
    text(L"visita", std::to_wstring(lastVisit));
    auto clean = [](std::wstring s) {
        for (auto& c : s) if (c == L'|' || c < 32) c = L' ';
        return s;
    };
    std::wstring all;
    int n = 1;
    for (auto& s : sources) {
        all += std::to_wstring(n++) + L"=" + std::to_wstring(s.id) + L"|" + std::to_wstring((int)s.kind) + (s.on ? L"|1" : L"|0");
        for (float v : {s.volume, s.x, s.y, s.w, s.opacity}) all += L"|" + std::to_wstring(std::lround(v * 10000));
        all += L"|" + clean(s.what) + L"|" + clean(s.name) + L"|";
        all += L'\0';
    }
    all += L'\0';
    WritePrivateProfileSectionW(L"Fuentes", all.c_str(), f.c_str());
    all.clear();
    for (auto& e : never) all += e + L"=1" + L'\0';
    all += L'\0';
    WritePrivateProfileSectionW(L"Nunca", all.c_str(), f.c_str());
}
