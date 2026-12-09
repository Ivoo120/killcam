#include "games.h"

#include <dwmapi.h>
#include <tlhelp32.h>
#include <winver.h>

#include <cstring>

namespace {

struct Known {
    const wchar_t* exe;
    const wchar_t* name;
};
// Games whose own description is missing or unhelpful, and games usually played in a window.
const Known kGames[] = {
    {L"cs2.exe", L"Counter-Strike 2"},
    {L"valorant-win64-shipping.exe", L"VALORANT"},
    {L"fortniteclient-win64-shipping.exe", L"Fortnite"},
    {L"gta5.exe", L"GTA V"},
    {L"gta5_enhanced.exe", L"GTA V"},
    {L"robloxplayerbeta.exe", L"Roblox"},
    {L"league of legends.exe", L"League of Legends"},
    {L"rocketleague.exe", L"Rocket League"},
    {L"r5apex.exe", L"Apex Legends"},
    {L"r5apex_dx12.exe", L"Apex Legends"},
    {L"overwatch.exe", L"Overwatch 2"},
    {L"cod.exe", L"Call of Duty"},
    {L"rainbowsix.exe", L"Rainbow Six Siege"},
    {L"tslgame.exe", L"PUBG"},
    {L"dota2.exe", L"Dota 2"},
    {L"minecraft.windows.exe", L"Minecraft"},
    {L"javaw.exe", L"Minecraft"},
    {L"rustclient.exe", L"Rust"},
    {L"escapefromtarkov.exe", L"Escape from Tarkov"},
};

// Things that also cover the whole screen.
const wchar_t* kNotGames[] = {
    L"explorer.exe", L"applicationframehost.exe", L"searchhost.exe", L"startmenuexperiencehost.exe", L"shellexperiencehost.exe", L"lockapp.exe",
    L"textinputhost.exe", L"taskmgr.exe", L"dwm.exe", L"snippingtool.exe", L"screenclippinghost.exe", L"systemsettings.exe", L"logonui.exe",
    L"chrome.exe", L"msedge.exe", L"firefox.exe", L"opera.exe", L"opera_gx.exe", L"brave.exe", L"vivaldi.exe", L"arc.exe", L"zen.exe",
    L"discord.exe", L"discordptb.exe", L"discordcanary.exe", L"vesktop.exe", L"vivocord.exe", L"spotify.exe", L"whatsapp.exe", L"telegram.exe",
    L"vlc.exe", L"mpc-hc64.exe", L"mpv.exe", L"potplayermini64.exe", L"microsoft.media.player.exe", L"video.ui.exe", L"photos.exe",
    L"steam.exe", L"steamwebhelper.exe", L"epicgameslauncher.exe", L"riotclientux.exe", L"riot client.exe", L"battle.net.exe", L"medal.exe", L"medalencoder.exe",
    L"obs64.exe", L"nvidia app.exe", L"nvidia overlay.exe", L"nvidia share.exe", L"wallpaper64.exe", L"rainmeter.exe", L"lively.exe",
    L"code.exe", L"devenv.exe", L"robloxstudiobeta.exe", L"blender.exe", L"photoshop.exe", L"adobe premiere pro.exe", L"afterfx.exe", L"resolve.exe",
    L"powerpnt.exe", L"winword.exe", L"excel.exe", L"acrobat.exe", L"mstsc.exe", L"claude.exe", L"recien.exe", L"killcam.exe", L"killcamtest.exe",
};

std::wstring description(const std::wstring& path) {
    DWORD z, n = GetFileVersionInfoSizeW(path.c_str(), &z);
    if (!n) return {};
    std::vector<BYTE> b(n);
    if (!GetFileVersionInfoW(path.c_str(), 0, n, b.data())) return {};
    struct { WORD lang, cp; }* tr;
    UINT len;
    if (!VerQueryValueW(b.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &len) || len < 4) return {};
    for (const wchar_t* field : {L"ProductName", L"FileDescription"}) {
        wchar_t q[80];
        swprintf(q, 80, L"\\StringFileInfo\\%04x%04x\\%ls", tr->lang, tr->cp, field);
        wchar_t* v;
        if (VerQueryValueW(b.data(), q, (void**)&v, &len) && len > 1) {
            std::wstring s(v, wcsnlen(v, len));
            while (!s.empty() && iswspace(s.back())) s.pop_back();
            if (s.size() > 1 && s != L"BootstrapPackagedGame" && s.find(L"Unreal") == std::wstring::npos) return s;
        }
    }
    return {};
}

bool startsWith(const std::wstring& s, const wchar_t* p) { return s.rfind(p, 0) == 0; }

bool cloaked(HWND w) {  // Windows keeps apps "open" without showing them
    DWORD c = 0;
    return SUCCEEDED(DwmGetWindowAttribute(w, 14, &c, sizeof c)) && c;
}

}  // namespace

std::wstring processPath(DWORD pid) {
    std::wstring p;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[1024];
        DWORD n = 1024;
        if (QueryFullProcessImageNameW(h, 0, b, &n)) p.assign(b, n);
        CloseHandle(h);
    }
    if (p.empty()) {  // some anti-cheats refuse even that question
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W e{};
        e.dwSize = sizeof e;
        if (snap != INVALID_HANDLE_VALUE) {
            for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
                if (e.th32ProcessID == pid) p = e.szExeFile;
            CloseHandle(snap);
        }
    }
    return p;
}

AppInfo foregroundApp() {
    AppInfo a;
    a.window = GetForegroundWindow();
    if (!a.window) return a;
    GetWindowThreadProcessId(a.window, &a.pid);
    // Asking for the path once per app is enough.
    static DWORD lastPid = 0;
    static std::wstring lastPath;
    if (a.pid != lastPid) {
        lastPid = a.pid;
        lastPath = processPath(a.pid);
    }
    a.path = lastPath;
    a.exe = exeKey(a.path);
    return a;
}

std::vector<AppInfo> openWindows() {
    std::vector<AppInfo> o;
    static std::map<DWORD, std::wstring> paths, last;
    last.swap(paths);
    paths.clear();
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
        if (!IsWindowVisible(w) || (GetWindow(w, GW_OWNER) && !(GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_APPWINDOW)) || (GetWindowLongW(w, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || cloaked(w)) continue;
        AppInfo a;
        wchar_t t[200] = L"", cls[64] = L"";
        GetWindowTextW(w, t, 200);
        GetClassNameW(w, cls, 64);
        GetWindowThreadProcessId(w, &a.pid);
        if (!t[0] || a.pid == GetCurrentProcessId() || !wcscmp(cls, L"Progman") || !wcscmp(cls, L"Windows.UI.Core.CoreWindow")) continue;
        auto it = last.find(a.pid);
        a.path = paths[a.pid] = it != last.end() ? it->second : processPath(a.pid);
        a.exe = exeKey(a.path);
        a.window = w;
        a.title = t;
        if (a.exe.empty() || startsWith(a.exe, L"killcam") || a.exe == L"textinputhost.exe") continue;
        o.push_back(a);
    }
    return o;
}

bool inView(HWND w, DWORD pid) {
    if (!IsWindowVisible(w) || IsIconic(w)) return false;
    HWND fg = GetForegroundWindow();
    DWORD p = 0;
    if (fg == w) return true;
    GetWindowThreadProcessId(fg, &p);
    if (fg && p == pid) return true;
    if (cloaked(w)) return false;
    RECT r, o, x;
    POINT at{0, 0};
    if (!GetClientRect(w, &r) || !ClientToScreen(w, &at)) return false;
    OffsetRect(&r, at.x, at.y);
    for (HWND t = GetTopWindow(nullptr); t && t != w; t = GetWindow(t, GW_HWNDNEXT)) {
        if (!IsWindowVisible(t) || IsIconic(t)) continue;
        GetWindowThreadProcessId(t, &p);
        if (p == pid || (GetWindowLongW(t, GWL_EXSTYLE) & WS_EX_TRANSPARENT)) continue;  // see-through overlays do not count
        if (GetWindowRect(t, &o) && IntersectRect(&x, &o, &r) && x.right - x.left > 8 && x.bottom - x.top > 8 && !cloaked(t)) return false;
    }
    return true;
}

bool isGame(const AppInfo& a, const Settings& s) {
    if (!a.window || a.exe.empty() || a.pid == GetCurrentProcessId() || !IsWindowVisible(a.window) || IsIconic(a.window)) return false;
    for (auto& n : s.never) if (a.exe == n) return false;
    for (auto n : kNotGames) if (a.exe == n) return false;
    RECT c;
    if (!GetClientRect(a.window, &c) || c.right < 640 || c.bottom < 400) return false;
    for (auto& g : kGames) if (a.exe == g.exe && wcscmp(g.exe, L"javaw.exe")) return true;
    if (a.exe.find(L"gtaprocess") != std::wstring::npos) return true;  // FiveM changes its file name with every build
    if (a.exe == L"javaw.exe") {
        wchar_t t[64] = L"";
        GetWindowTextW(a.window, t, 64);
        return wcsstr(t, L"Minecraft") != nullptr;
    }
    // Anything else counts when it covers the whole screen, taskbar included.
    wchar_t cls[64] = L"";
    GetClassNameW(a.window, cls, 64);
    if (!wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Progman") || !wcscmp(cls, L"Windows.UI.Core.CoreWindow")) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    POINT p{0, 0};
    if (!GetMonitorInfoW(MonitorFromWindow(a.window, MONITOR_DEFAULTTONEAREST), &mi) || !ClientToScreen(a.window, &p)) return false;
    OffsetRect(&c, p.x, p.y);
    const RECT& m = mi.rcMonitor;
    return c.left <= m.left + 1 && c.top <= m.top + 1 && c.right >= m.right - 1 && c.bottom >= m.bottom - 1;
}

std::wstring programName(const std::wstring& path) {
    std::wstring exe = exeKey(path);
    for (auto& g : kGames) if (exe == g.exe) return g.name;
    if (startsWith(exe, L"fivem")) return L"FiveM";
    if (startsWith(exe, L"redm")) return L"RedM";
    if (exe == L"discord.exe") return L"Discord";
    std::wstring d = description(path);
    if (d.empty()) {
        size_t s = path.find_last_of(L"\\/");
        d = s == std::wstring::npos ? path : path.substr(s + 1);
        if (d.size() > 4 && lower(d.substr(d.size() - 4)) == L".exe") d.resize(d.size() - 4);
        if (!d.empty()) CharUpperBuffW(d.data(), 1);
    }
    return safeFileName(d);
}
