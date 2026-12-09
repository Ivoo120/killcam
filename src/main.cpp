// The recorder: tray icon, hotkey and nothing else. While you play, this is all that exists.
#include "audio.h"
#include "blur.h"
#include "gallery.h"
#include "games.h"
#include "media.h"
#include "resource.h"
#include "update.h"
#include "video.h"

#include <mmsystem.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>

extern "C" {
#include <libavutil/log.h>
}

namespace {

constexpr UINT WM_TRAY = WM_APP + 1, WM_SAVED = WM_APP + 2;
constexpr int HOTKEY = 1, TIMER = 1, TIMER_TEST = 2;

HINSTANCE gInst;
HWND gWnd;
Settings gSet;
VideoBuffer gVideo;
Recorder gRec;
AudioCapture gAud;
Target gTarget;
Live* gLive = nullptr;
AppInfo gLastApp;        // last app in front that was not us, for "always record this"
bool gPaused = false, gTesting = false, gHotkeyOk = false;
int gMissing = 0, gSeen = 0;
HWND gCandidate = nullptr;
std::wstring gTold;
std::atomic<int> gCopying{0}, gSaving{0};
HICON gIdle, gOn;
UINT gTaskbarCreated;

struct SaveResult {
    std::wstring path, error;
    bool test;
};

// ------------------------------------------------------------ sounds

std::vector<BYTE> tones(std::initializer_list<std::pair<double, double>> notes) {  // frequency, start
    const int rate = 44100;
    int n = rate * 34 / 100;
    std::vector<int16_t> pcm(n, 0);
    for (auto [f, at] : notes)
        for (int i = (int)(at * rate); i < n; i++) {
            double t = (double)i / rate - at;
            pcm[i] = (int16_t)std::clamp(pcm[i] + 7000 * std::sin(6.283185 * f * t) * std::min(1.0, t / .006) * std::exp(-t * 14), -32000.0, 32000.0);
        }
    std::vector<BYTE> w(44 + n * 2);
    auto u32 = [&](int o, DWORD v) { memcpy(&w[o], &v, 4); };
    auto u16 = [&](int o, WORD v) { memcpy(&w[o], &v, 2); };
    memcpy(&w[0], "RIFF", 4); u32(4, 36 + n * 2); memcpy(&w[8], "WAVEfmt ", 8); u32(16, 16); u16(20, 1); u16(22, 1);
    u32(24, rate); u32(28, rate * 2); u16(32, 2); u16(34, 16); memcpy(&w[36], "data", 4); u32(40, n * 2);
    memcpy(&w[44], pcm.data(), n * 2);
    return w;
}

void sound(bool good) {
    if (!gSet.beep) return;
    static const auto ok = tones({{880, 0}, {1318.5, .085}}), bad = tones({{330, 0}, {262, .11}});
    PlaySoundW((LPCWSTR)(good ? ok : bad).data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// ------------------------------------------------------------ tray

std::wstring status() {
    if (gPaused) return L"Grabación en pausa";
    if (gTesting) return L"Grabando una prueba de pantalla";
    if (!gRec.running()) return L"Esperando";
    std::wstring p = gRec.problem();
    return p.empty() ? L"Grabando " + gTarget.name : L"Problema con " + gTarget.name;
}

void tray(DWORD msg, const std::wstring& title = L"", const std::wstring& text = L"") {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = gWnd;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = gRec.running() && !gPaused ? gOn : gIdle;
    lstrcpynW(n.szTip, (L"Killcam. " + status()).c_str(), ARRAYSIZE(n.szTip));
    if (!text.empty()) {
        n.uFlags |= NIF_INFO;
        lstrcpynW(n.szInfoTitle, title.c_str(), ARRAYSIZE(n.szInfoTitle));
        lstrcpynW(n.szInfo, text.c_str(), ARRAYSIZE(n.szInfo));
        n.dwInfoFlags = NIIF_USER | NIIF_NOSOUND;
    }
    Shell_NotifyIconW(msg, &n);
    SetWindowTextW(gWnd, status().c_str());  // the gallery reads it from here
}
// One place for messages: with the window open and in sight they show up there, at the bottom, like every
// other message. Only with the window closed or minimised does Windows show them next to the clock.
void tell(const std::wstring& title, const std::wstring& text) {
    HWND g = FindWindowW(kGalleryClass, nullptr);
    if (g && IsWindowVisible(g) && !IsIconic(g)) {
        std::wstring both = title + L'\n' + text;
        COPYDATASTRUCT d{kNoticeData, (DWORD)((both.size() + 1) * sizeof(wchar_t)), (void*)both.c_str()};
        DWORD_PTR r = 0;
        if (SendMessageTimeoutW(g, WM_COPYDATA, (WPARAM)gWnd, (LPARAM)&d, SMTO_ABORTIFHUNG, 1000, &r) && r) return;
    }
    tray(NIM_MODIFY, title, text);
}

void bindKey(bool speak = true) {
    UnregisterHotKey(gWnd, HOTKEY);
    gHotkeyOk = RegisterHotKey(gWnd, HOTKEY, gSet.mods | MOD_NOREPEAT, gSet.key);
    logLine("hotkey %s: %s", narrow(keyName(gSet.key, gSet.mods)).c_str(), gHotkeyOk ? "ok" : "taken by another program");
    if (!gHotkeyOk && speak) tell(L"La tecla " + keyName(gSet.key, gSet.mods) + L" está ocupada", L"Otro programa la está usando. Elegí otra en la configuración de Killcam.");
}

// ------------------------------------------------------------ recording

std::vector<TrackPtr> makeTracks() {
    std::vector<TrackPtr> o;
    for (auto& s : gSet.sources) if (s.isSound()) {
        auto t = std::make_shared<Track>();
        t->id = s.id;
        t->kind = s.kind;
        t->name = soundLabel(s);  // the track in the clip carries the name of the microphone or the headphones
        t->what = s.what;
        t->gain = s.on ? s.volume : 0;
        o.push_back(t);
    }
    return o;
}

void startRecording(const Target& t) {
    gTarget = t;
    gTold.clear();
    gMissing = 0;
    logLine("recording %s (%s, process %lu)", narrow(t.name).c_str(), narrow(t.exe).c_str(), (unsigned long)t.pid);
    // The window goes away when you start to play, not when you pick something from it.
    if (!gTesting && gSet.hide && t.window && t.window == GetForegroundWindow()) if (HWND g = FindWindowW(kGalleryClass, nullptr)) PostMessageW(g, GM_GAME, 0, 0);
    gAud.start(t.pid, makeTracks(), gSet.seconds, gLive, false);
    gRec.start(t, gSet, &gVideo, gLive);
    if (gLive) {
        lstrcpynW(gLive->name, t.name.c_str(), ARRAYSIZE(gLive->name));
        gLive->source = t.source;
    }
    tray(NIM_MODIFY);
}

void stopRecording() {
    if (!gRec.running()) return;
    for (int i = 0; gCopying && i < 100; i++) Sleep(10);  // a clip asked for a moment ago still needs the memory
    logLine("stopped recording %s", narrow(gTarget.name).c_str());
    gRec.stop();
    gAud.stop();
    gTarget = Target();
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);  // the memory of the buffer goes back to the game
    if (gLive) {
        gLive->source = 0;
        gLive->kept = 0;
        gLive->state = Live::Waiting;
    }
    tray(NIM_MODIFY);
}

void restartRecording() {
    if (!gRec.running() || gTesting) return;
    Target t = gTarget;
    stopRecording();
    startRecording(t);
}

// The picture and sound of "now" need a moment to get out of the encoder, so the copy is taken a little later, on its own thread.
void saveClip(int seconds, bool test) {
    if (!gRec.running()) {
        if (!test) sound(false);
        return;
    }
    // If the game has been covered for a while, "the last seconds" are the last ones that were seen.
    int64_t to = now100(), seen = gVideo.last();
    if (seen && to - seen > kSecond / 2) to = seen;
    int64_t from = to - seconds * kSecond;
    if (!test) sound(gRec.problem().empty());
    auto tracks = gAud.tracks();
    std::wstring name = test ? L"Prueba" : gTarget.name;
    SYSTEMTIME t;
    GetLocalTime(&t);
    gSaving++;
    gCopying++;
    int kbps = gSet.audioKbps;
    std::thread([=] {
        Sleep(350);
        Clip clip = copyClip(gVideo, tracks, from, to);
        clip.audioKbps = kbps;
        gCopying--;
        auto* r = new SaveResult{};
        r->test = test;
        std::wstring dir = clipsFolder() + L"\\" + name;
        CreateDirectoryW(dir.c_str(), nullptr);
        wchar_t stamp[64];
        swprintf(stamp, 64, L" %04d-%02d-%02d %02d.%02d.%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        r->path = dir + L"\\" + name + stamp + L".mp4";
        auto taken = [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES || GetFileAttributesW((p + L".parcial").c_str()) != INVALID_FILE_ATTRIBUTES; };
        for (int i = 2; taken(r->path) && i < 100; i++) r->path = dir + L"\\" + name + stamp + L" (" + std::to_wstring(i) + L").mp4";
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);  // the game comes first
        int64_t began = now100();
        std::wstring part = r->path + L".parcial";
        std::string e = writeClip(part, clip);
        if (e.empty() && !MoveFileExW(part.c_str(), r->path.c_str(), 0)) e = "no se pudo dejar el archivo en la carpeta";
        if (!e.empty()) DeleteFileW(part.c_str());
        double len = clip.video.empty() ? 0 : (clip.video.back().time - clip.video.front().time) / 1e7;
        logLine("clip %s: %.1f s, saved in %.2f s %s", narrow(r->path).c_str(), len, (now100() - began) / 1e7, e.c_str());
        r->error = widen(e);
        gSaving--;
        PostMessageW(gWnd, WM_SAVED, 0, (LPARAM)r);
    }).detach();
}

HMONITOR screenNamed(const std::wstring& name) {
    struct Find { const std::wstring& name; HMONITOR m; } f{name, nullptr};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
        auto* f = (Find*)p;
        MONITORINFOEXW i{};
        i.cbSize = sizeof i;
        if (GetMonitorInfoW(m, &i) && f->name == i.szDevice) f->m = m;
        return !f->m;
    }, (LPARAM)&f);
    return f.m;  // nullptr: that screen is not connected now
}

// Goes down the list of sources and returns the first one that can be recorded right now.
Target choose(const AppInfo& front) {
    Target t;
    std::vector<AppInfo> open;
    bool looked = false;
    for (auto& s : gSet.sources) {
        if (!s.on || !s.isCapture()) continue;
        t.source = s.id;
        if (s.kind == Source::Screen) {
            t.monitor = screenNamed(s.what);
            if (!t.monitor) continue;
            t.name = safeFileName(s.name);
            return t;
        }
        AppInfo a = front;
        if (s.kind == Source::Auto) {
            if (!isGame(front, gSet)) continue;
        } else {
            std::wstring key = exeKey(s.what);
            auto fits = [&](const AppInfo& w) {
                RECT r;
                return w.exe == key && w.window && IsWindowVisible(w.window) && !IsIconic(w.window) && GetClientRect(w.window, &r) && r.right >= 320 && r.bottom >= 200;
            };
            if (!fits(front)) {
                if (!looked) open = openWindows();
                looked = true;
                a.window = nullptr;
                for (auto& w : open) if (fits(w) && inView(w.window, w.pid)) {
                    a = w;
                    break;
                }
                if (!a.window) continue;
            }
        }
        t.window = a.window;
        t.pid = a.pid;
        t.exe = a.exe;
        t.name = s.kind == Source::App ? safeFileName(s.name) : programName(a.path);
        return t;
    }
    t.source = 0;
    return t;
}

int place(int id) {
    for (size_t i = 0; i < gSet.sources.size(); i++) if (gSet.sources[i].id == id) return (int)i;
    return 1000;
}

// While nothing is being recorded, the open window still shows that the microphone works.
void meters() {
    if (gRec.running()) return;
    bool want = gLive && gLive->watched() && !gPaused;
    if (want && !gAud.running()) gAud.start(0, makeTracks(), 0, gLive, true);
    if (!want && gAud.running()) gAud.stop();
    if (gLive) gLive->state = gPaused ? Live::Paused : Live::Waiting;
}

void watch() {
    AppInfo a = foregroundApp();
    if (a.window && a.pid != GetCurrentProcessId() && !a.exe.empty() && a.exe != L"explorer.exe" && a.exe.rfind(L"killcam", 0)) gLastApp = a;
    meters();
    if (gPaused || gTesting) return;

    if (gRec.running()) {
        std::wstring p = gRec.problem();
        if (p != gTold) {
            gTold = p;
            if (gLive) lstrcpynW(gLive->problem, p.c_str(), ARRAYSIZE(gLive->problem));
            if (!p.empty()) {
                logLine("problem: %s", narrow(p).c_str());
                tell(L"No estoy grabando " + gTarget.name, p);
            } else tray(NIM_MODIFY);
        }
        if (!p.empty() && gLive) gLive->state = Live::Problem;
        if (gTarget.window && !IsWindow(gTarget.window)) {
            if (++gMissing >= 3) stopRecording();
        } else gMissing = 0;
        // The usual case, every second while you play: the same game is still in front.
        if (gRec.running() && gTarget.window && a.pid == gTarget.pid && (a.window == gTarget.window || IsWindowVisible(gTarget.window))) {
            gCandidate = nullptr;
            return;
        }
    }
    Target t = choose(a);
    bool same = gRec.running() && t.source == gTarget.source && t.pid == gTarget.pid && t.monitor == gTarget.monitor;
    // Leaving the game for a moment does not throw away what it has in memory just to film the desktop.
    bool lesser = gRec.running() && gTarget.window && !t.window && place(t.source) > place(gTarget.source);
    if (!t.source || same || lesser) {
        gCandidate = nullptr;
        return;
    }
    // Two looks in a row, so a splash screen or a loading video does not count.
    HWND c = t.window ? t.window : GetDesktopWindow();
    if (c != gCandidate) {
        gCandidate = c;
        gSeen = 0;
    }
    if (++gSeen < 2 && t.window) return;
    gCandidate = nullptr;
    stopRecording();
    startRecording(t);
}

void testClip() {
    stopRecording();
    gTesting = true;
    Target t;
    POINT p;
    GetCursorPos(&p);
    t.monitor = MonitorFromPoint(p, MONITOR_DEFAULTTOPRIMARY);
    t.name = L"Prueba";
    startRecording(t);
    SetTimer(gWnd, TIMER_TEST, 6500, nullptr);
}

// ------------------------------------------------------------ menu

// The opening animation is only for when the whole program starts, never when it was already running.
void openGallery(bool intro = false) {
    if (HWND g = FindWindowW(kGalleryClass, nullptr)) {
        if (IsIconic(g)) ShowWindow(g, SW_RESTORE);
        SetForegroundWindow(g);
        return;
    }
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring line = L"\"" + std::wstring(p) + (intro ? L"\" --galeria --intro" : L"\" --galeria");
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    AllowSetForegroundWindow(ASFW_ANY);
    if (CreateProcessW(p, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else logLine("could not open the gallery: %lu", GetLastError());
}

void showMenu() {
    HMENU m = CreatePopupMenu();
    auto item = [&](UINT id, const std::wstring& t, bool enabled = true) { AppendMenuW(m, MF_STRING | (enabled ? 0 : MF_GRAYED), id, t.c_str()); };
    item(0, status(), false);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(C_OPEN, L"Abrir Killcam");
    SetMenuDefaultItem(m, C_OPEN, FALSE);
    item(C_CLIP, L"Clipear ahora\t" + keyName(gSet.key, gSet.mods), gRec.running() && !gTesting);
    item(C_PAUSE, gPaused ? L"Reanudar grabación" : L"Pausar grabación");
    item(C_FOLDER, L"Abrir carpeta de clips");
    if (gRec.running() && !gTesting) item(C_REMOVE, L"No grabar nunca " + gTarget.exe);
    else if (!gLastApp.exe.empty()) item(C_ADD, L"Grabar siempre " + gLastApp.exe);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(C_QUIT, L"Salir");
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(gWnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, gWnd, nullptr);
    PostMessageW(gWnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

void remember(const AppInfo& a, bool record) {
    gSet.load();  // the window writes to the same file
    std::erase_if(gSet.sources, [&](const Source& s) { return s.kind == Source::App && exeKey(s.what) == a.exe; });
    std::erase(gSet.never, a.exe);
    if (record) {
        Source s;
        s.id = gSet.newId();
        s.kind = Source::App;
        s.what = a.path;
        s.name = programName(a.path);
        gSet.sources.insert(gSet.sources.begin(), s);
    } else gSet.never.push_back(a.exe);
    gSet.save();
}

void command(int c) {
    switch (c) {
        case C_OPEN: openGallery(); break;
        case C_CLIP: saveClip(gSet.seconds, false); break;
        case C_PAUSE:
            gPaused = !gPaused;
            if (gPaused) stopRecording();
            watch();
            tray(NIM_MODIFY);
            break;
        case C_FOLDER: ShellExecuteW(nullptr, L"open", clipsFolder().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
        case C_ADD: remember(gLastApp, true); break;
        case C_REMOVE: {
            AppInfo a;
            a.exe = gTarget.exe;
            stopRecording();
            remember(a, false);
            break;
        }
        case C_QUIT:
            if (HWND g = FindWindowW(kGalleryClass, nullptr)) PostMessageW(g, WM_CLOSE, 0, 0);
            DestroyWindow(gWnd);
            break;
    }
}

// The window changed the settings file. Recording only restarts if something that affects it is different.
LRESULT reload() {
    Settings old = gSet;
    gSet.load();
    bool same = old.seconds == gSet.seconds && old.height == gSet.height && old.fps == gSet.fps && old.stretch == gSet.stretch &&
                old.mbps == gSet.mbps && old.rate == gSet.rate && old.cq == gSet.cq && old.preset == gSet.preset && old.codec == gSet.codec && old.encoder == gSet.encoder;
    if (gAud.running()) {
        auto& now = gAud.tracks();
        auto want = makeTracks();
        if (want.size() > kMaxSounds) want.resize(kMaxSounds);
        bool sounds = now.size() == want.size();
        for (size_t i = 0; sounds && i < now.size(); i++) sounds = now[i]->id == want[i]->id && now[i]->what == want[i]->what && now[i]->name == want[i]->name;
        if (sounds) {  // volume and mute apply on the spot
            bool woke = false;
            for (size_t i = 0; i < now.size(); i++) {
                woke = woke || (now[i]->gain == 0) != (want[i]->gain == 0);
                now[i]->gain = want[i]->gain.load();
            }
            if (woke) gAud.nudge();
        } else if (gAud.levelsOnly()) gAud.stop();
        else same = false;
    }
    if (gRec.running() && !gTesting) {
        Source* s = gSet.find(gTarget.source);
        bool banned = s && s->kind == Source::Auto && std::count(gSet.never.begin(), gSet.never.end(), gTarget.exe);
        if (!s || !s->on || banned) stopRecording();
        else if (!same) {
            if (s->kind != Source::Auto) gTarget.name = safeFileName(s->name);
            restartRecording();
        } else gRec.setLayers(gSet.sources);
    }
    if (old.beep != gSet.beep) sound(true);
    bool bound = old.key == gSet.key && old.mods == gSet.mods && gHotkeyOk;
    if (!bound) bindKey(false);
    watch();
    return gHotkeyOk ? 1 : 2;
}

// Version 0.2 and earlier had another name: if one is running, it steps aside.
void replaceOldVersion() {
    HWND w = FindWindowW(L"Recien", nullptr);
    if (w) {
        logLine("closing the old version");
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (HWND g = FindWindowW(L"RecienGaleria", nullptr)) PostMessageW(g, WM_CLOSE, 0, 0);
        PostMessageW(w, WM_COMMAND, C_QUIT, 0);
        if (p) {
            WaitForSingleObject(p, 6000);
            CloseHandle(p);
        }
    }
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &k)) return;
    if (RegQueryValueExW(k, L"Recien", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        RegDeleteValueW(k, L"Recien");
        startWithWindows(true);
    }
    RegCloseKey(k);
}

constexpr int kVersion = 810;  // 0.8.1

LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == gTaskbarCreated && m) {  // Explorer restarted and lost the icon
        tray(NIM_ADD);
        return 0;
    }
    switch (m) {
        case WM_HOTKEY:
            if (gTesting || gPaused) sound(false);
            else saveClip(gSet.seconds, false);
            return 0;
        case WM_TIMER:
            if (wp == TIMER_TEST) {
                KillTimer(w, TIMER_TEST);
                saveClip(5, true);
            } else watch();
            return 0;
        case WM_TRAY:
            if (lp == WM_LBUTTONUP) openGallery();
            if (lp == WM_RBUTTONUP) showMenu();
            return 0;
        case RM_RELOAD: return reload();
        case RM_KEYOFF:
            UnregisterHotKey(w, HOTKEY);
            gHotkeyOk = false;
            return 0;
        case RM_LOOK: watch(); return 0;
        case RM_BLURDONE:
            if (wp) tell(L"Tu clip con blur está listo", L"Está en Clips, en lugar del original.");
            else tell(L"El blur no se pudo terminar", L"Abrí Killcam y mirá la pestaña Blur.");
            return 0;
        case RM_TEST:
            if (!gTesting && !gPaused) testClip();
            return 0;
        case WM_COMMAND: command(LOWORD(wp)); return 0;
        case WM_SAVED: {
            std::unique_ptr<SaveResult> r((SaveResult*)lp);
            if (r->error.empty()) if (HWND g = FindWindowW(kGalleryClass, nullptr)) PostMessageW(g, GM_SAVED, 0, 0);
            if (r->test) {
                std::wstring p = gRec.problem();
                stopRecording();
                gTesting = false;
                tray(NIM_MODIFY);
                if (r->error.empty()) openGallery();
                else tell(L"La prueba falló", p.empty() ? L"Motivo: " + r->error + L". Mirá el registro en Configuración." : p);
            } else if (!r->error.empty()) {
                sound(false);
                tell(L"No pude guardar el clip", L"Motivo: " + r->error + L".");
            }
            return 0;
        }
        case WM_ENDSESSION:
            if (!wp) return 0;
            [[fallthrough]];
        case WM_DESTROY: {
            stopRecording();
            for (int i = 0; gSaving && i < 100; i++) Sleep(50);  // let a clip that is being written finish
            NOTIFYICONDATAW n{};
            n.cbSize = sizeof n;
            n.hWnd = w;
            n.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &n);
            logLine("closed");
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(w, m, wp, lp);
}

// Windows 11 slows down timers of programs without a window. A recorder cannot live with that.
void askForSteadyTimers() {
    struct { ULONG version, control, state; } p{1, 0x1 | 0x4, 0};  // EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION, both off
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    if (auto f = (Fn)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation")) f(GetCurrentProcess(), 4, &p, sizeof p);
}

int selfTest(const std::wstring& out);

}  // namespace

static const wchar_t kRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

std::wstring keyName(UINT key, UINT mods) {
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl + ";
    if (mods & MOD_ALT) s += L"Alt + ";
    if (mods & MOD_SHIFT) s += L"Shift + ";
    if (key >= VK_F1 && key <= VK_F24) return s + L"F" + std::to_wstring(key - VK_F1 + 1);
    UINT sc = MapVirtualKeyW(key, MAPVK_VK_TO_VSC);
    bool ext = key == VK_INSERT || key == VK_DELETE || key == VK_HOME || key == VK_END || key == VK_PRIOR || key == VK_NEXT || (key >= VK_LEFT && key <= VK_DOWN);
    wchar_t b[64] = L"";
    GetKeyNameTextW((LONG)(sc << 16 | (ext ? 1 << 24 : 0)), b, 64);
    return s + (b[0] ? b : L"?");
}

bool startsWithWindows() { return RegGetValueW(HKEY_CURRENT_USER, kRun, L"Killcam", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS; }

void startWithWindows(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRun, 0, KEY_SET_VALUE, &k)) return;
    if (on) {
        wchar_t p[MAX_PATH];
        GetModuleFileNameW(nullptr, p, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(p) + L"\" --fondo";
        RegSetValueExW(k, L"Killcam", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)(v.size() + 1) * 2);
    } else RegDeleteValueW(k, L"Killcam");
    RegCloseKey(k);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR args, int) {
    gInst = inst;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    logOpen(dataFolder() + L"\\registro.txt");
    av_log_set_level(AV_LOG_WARNING);
    av_log_set_callback([](void* c, int level, const char* fmt, va_list v) {
        if (level > AV_LOG_WARNING) return;
        char b[800];
        int prefix = 1;
        av_log_format_line2(c, level, fmt, v, b, sizeof b, &prefix);
        size_t n = strlen(b);
        while (n && b[n - 1] == '\n') b[--n] = 0;
        if (n) logLine("ffmpeg: %s", b);
    });
    if (!wcsncmp(args, L"--selftest", 10)) return selfTest(args[10] ? args + 11 : L".");
    auto quoted = [](const wchar_t* s) {
        std::wstring o = s;
        while (!o.empty() && (o.front() == L' ' || o.front() == L'"')) o.erase(o.begin());
        while (!o.empty() && (o.back() == L' ' || o.back() == L'"')) o.pop_back();
        return o;
    };
    if (!wcsncmp(args, L"--blur-vista", 12)) return runBlur(quoted(args + 12), true);
    if (!wcsncmp(args, L"--blur", 6)) return runBlur(quoted(args + 6), false);
    if (!wcsncmp(args, L"--galeria", 9)) return runGallery(inst, wcsstr(args, L"--intro") != nullptr);
    bool quiet = !wcscmp(args, L"--fondo");

    HANDLE one = CreateMutexW(nullptr, TRUE, L"KillcamRunning");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Another version is running, maybe the one this file replaces: it steps aside and this one takes over.
        HWND old = FindWindowW(kRecorderClass, nullptr);
        if (old && (int)(intptr_t)GetPropW(old, L"KillcamVersion") != kVersion) {
            logLine("replacing a running version %d", (int)(intptr_t)GetPropW(old, L"KillcamVersion"));
            if (HWND g = FindWindowW(kGalleryClass, nullptr)) PostMessageW(g, WM_CLOSE, 0, 0);
            PostMessageW(old, WM_COMMAND, C_QUIT, 0);
            DWORD r = WaitForSingleObject(one, 8000);
            if (r != WAIT_OBJECT_0 && r != WAIT_ABANDONED) return 0;
        } else {
            if (!quiet) openGallery();
            return 0;
        }
    }
    askForSteadyTimers();
    logLine("---- Killcam %s ----", VERSION_TEXT);
    replaceOldVersion();
    clipsFolder();
    cleanOldVersion();
    gSet.load();
    for (auto& s : gSet.sources) if (s.kind == Source::App && s.name == s.what) s.name = programName(s.what), gSet.save();  // they came from 0.2 without a name
    gLive = createLive();

    int sm = GetSystemMetrics(SM_CXSMICON);
    gIdle = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_IDLE), IMAGE_ICON, sm, sm, 0);
    gOn = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_REC), IMAGE_ICON, sm, sm, 0);
    gTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = inst;
    c.lpszClassName = kRecorderClass;
    RegisterClassW(&c);
    gWnd = CreateWindowW(kRecorderClass, L"Killcam", 0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    SetPropW(gWnd, L"KillcamVersion", (HANDLE)(intptr_t)kVersion);
    tray(NIM_ADD);
    bindKey();
    if (gSet.firstRun) {
        gSet.firstRun = false;
        gSet.save();
        if (gHotkeyOk && quiet) tell(L"Killcam está listo", L"Abrí un juego y tocá " + keyName(gSet.key, gSet.mods) + L" para guardar lo que acaba de pasar.");
    }
    if (startsWithWindows()) startWithWindows(true);  // the program may have been moved to another folder
    if (!quiet) openGallery(true);
    SetTimer(gWnd, TIMER, 1000, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CloseHandle(one);
    CoUninitialize();
    return 0;
}

#include "selftest.inc"
