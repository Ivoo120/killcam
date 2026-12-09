// Everything the window is made of. gallery.cpp draws the clips and the settings; studio.cpp, the studio.
#pragma once
#include "gallery.h"
#include "audio.h"
#include "blur.h"
#include "canvas.h"
#include "games.h"
#include "library.h"
#include "perf.h"
#include "update.h"
#include "resource.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <set>

namespace ui {

// Black, white and the greys in between. Things are told apart by how light they are, not by outlines.
constexpr uint32_t cBg = 0x000000, cPanel = 0x0F0F0F, cRaised = 0x1A1A1A, cRaised2 = 0x262626, cLine = 0x1C1C1C, cLine2 = 0x3D3D3D, cInk = 0xF5F5F5, cMute = 0x939393, cDim = 0x646464, cOn = 0xFFFFFF, cBad = 0xFF6B5E;
constexpr float kBar = 60;  // height of the bar at the top
constexpr UINT WM_WORK = WM_APP + 1, WM_EDITED = WM_APP + 2, WM_SHOT = WM_APP + 3, GM_UPDATE = WM_APP + 31;
constexpr int THUMB_W = 440, THUMB_H = 248;

struct Item {
    ClipFile f;
    MediaInfo info;
    bool ready = false, failed = false, fresh = false;
    ComPtr<ID2D1Bitmap> thumb;
    uint64_t drawn = 0;
};
using ItemPtr = std::shared_ptr<Item>;

// ------------------------------------------------------------ background work

struct Work {
    enum Kind { Thumb, Strip, Cut } kind;
    std::wstring path, out;
    double a = 0, b = 0;
    int index = 0, count = 0, serial = 0;
    bool replace = false;
    uint64_t written = 0;
};
struct Done {
    Work w;
    MediaInfo info;
    Picture pic;
    std::string error;
};

class Worker {
public:
    void start(HWND to) {
        to_ = to;
        t_ = std::thread([this] { run(); });
    }
    void stop() {
        if (!t_.joinable()) return;
        {
            std::lock_guard<std::mutex> l(m_);
            stop_ = true;
        }
        cv_.notify_all();
        t_.join();
    }
    void add(Work w) {
        {
            std::lock_guard<std::mutex> l(m_);
            first_.push_back(std::move(w));
        }
        cv_.notify_all();
    }
    void dropStrips() {
        std::lock_guard<std::mutex> l(m_);
        std::erase_if(first_, [](const Work& w) { return w.kind == Work::Strip; });
    }
    // Thumbnails are asked for again on every paint: only what is on screen right now matters.
    void want(std::vector<Work> w) {
        {
            std::lock_guard<std::mutex> l(m_);
            thumbs_.assign(w.begin(), w.end());
            std::erase_if(thumbs_, [&](const Work& x) { return flying_.count(x.path); });
        }
        cv_.notify_all();
    }
    void landed(const std::wstring& p) {
        std::lock_guard<std::mutex> l(m_);
        flying_.erase(p);
    }

private:
    void run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (;;) {
            auto* d = new Done;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [&] { return stop_ || !first_.empty() || !thumbs_.empty(); });
                // A cut that was asked for is finished even if the window is closing.
                while (stop_ && !first_.empty() && first_.front().kind != Work::Cut) first_.pop_front();
                if (stop_ && first_.empty()) {
                    delete d;
                    return;
                }
                auto& q = first_.empty() ? thumbs_ : first_;
                d->w = q.front();
                q.pop_front();
                if (d->w.kind == Work::Thumb) flying_.insert(d->w.path);
            }
            Work& w = d->w;
            if (w.kind == Work::Thumb) {
                d->info = readInfo(w.path);
                // People press the key right after something happens: the good part is near the end.
                if (d->info.ok) d->pic = grabPicture(w.path, std::max(0.0, d->info.duration - 3.5), THUMB_W, THUMB_H);
            } else if (w.kind == Work::Strip) {
                d->pic = grabPicture(w.path, w.a, 160, 92);
            } else {
                std::wstring part = w.out + L".parcial";
                d->error = cutClip(w.path, part, w.a, w.b);
                if (d->error.empty()) {
                    copyFileTime(w.path, part);
                    if (w.replace && !moveToBin(w.path)) d->error = "no se pudo mover el original a la papelera";
                    else if (!MoveFileExW(part.c_str(), w.out.c_str(), 0)) d->error = "no se pudo dejar el archivo en la carpeta";
                }
                if (!d->error.empty()) DeleteFileW(part.c_str());
                logLine("cut %s [%.2f, %.2f] -> %s %s", narrow(w.path).c_str(), w.a, w.b, narrow(w.out).c_str(), d->error.c_str());
            }
            if (!PostMessageW(to_, WM_WORK, 0, (LPARAM)d)) delete d;
        }
    }
    HWND to_ = nullptr;
    std::thread t_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Work> first_, thumbs_;
    std::set<std::wstring> flying_;
    bool stop_ = false;
};

// ------------------------------------------------------------ the window

struct Hit {
    Box b;
    int id;
    std::function<void()> click, menu;
    std::function<void(float, float, int)> drag;  // x, y, phase: 0 press, 1 move, 2 release
    LPCWSTR cursor;
    std::wstring file;                            // can be dragged out of the window
    std::function<void(int)> wheel;               // steps, up is positive
    std::wstring tip;                             // shown when the mouse rests on it, with its key
};

struct MenuItem {
    std::wstring label;
    int icon = -1;
    std::function<void()> act;                    // an item without one is only a line
    bool danger = false;
    std::wstring note;                            // small, at the right
};

// A window that can be chosen, with a still picture of it.
struct Choice {
    std::wstring path, name, title;
    HWND window = nullptr;
    ComPtr<ID2D1Bitmap> shot;
};
struct Shot {
    HWND window;
    int serial;
    Picture pic;
};

// What only the window cares about, in its own file so the recorder never writes over it.
struct Prefs {
    bool welcomed = false;      // the three steps of the first time were seen
    int sort = 0;               // 0 newest, 1 oldest, 2 longest, 3 heaviest
    int filter = 0;             // 0 all, 1 blurred, 2 not blurred
    bool autoUpdate = true;
    uint64_t checked = 0;       // last time GitHub was asked, as a FILETIME
    std::set<std::wstring> favorites;  // full paths
    void load();
    void save() const;
};

// Looking for and installing a new version happens on a thread; this is what it leaves for the window.
struct UpdateState {
    enum { Idle, Checking, Available, Latest, Failed, Installing, InstallFailed };
    std::atomic<int> state{Idle};
    std::atomic<float> progress{0};
    Release release;
    std::string error;
    bool manual = false;
};

class Gallery {
public:
    int run(HINSTANCE inst, bool intro);

private:
    enum View { Studio, All, Game, Clip, Config, Blur, Favs };
    bool clipsView() const { return view_ == All || view_ == Game || view_ == Favs; }

    static LRESULT CALLBACK wndProc(HWND w, UINT m, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK editProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR);
    LRESULT proc(UINT m, WPARAM wp, LPARAM lp);

    void rescan();
    void go(View v, const std::wstring& game = L"");
    void openClip(ItemPtr i);
    void closeClip();
    void removeClip(ItemPtr i);
    void removeClips(std::vector<ItemPtr> l);
    void flushRemoved();
    void cardClick(ItemPtr i);
    std::vector<ItemPtr> selection();
    void selectionBar(Box all);
    bool isFav(const std::wstring& path) const { return prefs_.favorites.count(path) > 0; }
    void favorite(std::vector<ItemPtr> l);
    void step(int by);           // the clip before or after, in the viewer
    void sortMenu(float x, float y);
    void filterMenu(float x, float y);
    void drawWelcome(Box all);
    void finishWelcome();
    void checkUpdate(bool manual);
    void startUpdate();
    void drawTip(Box all);
    void tip(const std::wstring& t) { if (!hits_.empty()) hits_.back().tip = t; }
    void startMicTest(int id);
    void renameClip(const std::wstring& to);
    void saveCut(bool replace);
    void toast(const std::wstring& s, std::function<void()> undo = nullptr, const std::wstring& label = L"Deshacer", const std::wstring& sub = L"");
    void finished(Done* d);
    bool key(WPARAM k, bool sys);
    void changed(bool restart = true);
    void clipMenu(ItemPtr i);
    void copy(ItemPtr i);
    ItemPtr find(const std::wstring& path);
    std::vector<ItemPtr> shown();

    void paint();
    void topbar(Box b, float in);
    void playIntro(Box all);
    void navigation(float cx);
    void scrollbar(Box b);
    float arrive(int order);
    void settle();
    float iconButton(float x, float y, Icon icon, int id, std::function<void()> click, bool danger = false);
    LRESULT frameHit(LPARAM lp);
    void list(Box b);
    void viewer(Box b);
    void timeline(Box b);
    void settings(Box b);

    float anim(int id, float target, float speed = 14);
    bool hot(int id) const { return hover_ == id; }
    void hit(const Box& b, int id, std::function<void()> click, LPCWSTR cursor = (LPCWSTR)IDC_HAND);
    float button(float x, float y, const std::wstring& label, int icon, int id, std::function<void()> click, bool main = false, float minW = 0, float h = 36);
    float round(float cx, float cy, float r, Icon icon, int id, std::function<void()> click, bool main = false);
    void toggle(float x, float y, bool on, int id, std::function<void()> click);
    template <class T> void segments(float right, float y, int id, std::vector<std::pair<T, std::wstring>> o, T now, std::function<void(T)> set);
    void place(HWND e, const Box& b, bool show);
    void dirty() { dirty_ = true; }

    // Studio (studio.cpp)
    void studio(Box b);
    void stage(Box b);
    void sourceList(Box b);
    void sounds(Box b);
    void clipDial(Box b);
    void fader(Box b, Source& s, int index);
    void layersOnStage(Box pic);
    void stageMessage(Box b);
    void addSource(Source s, const std::wstring& said);
    void removeSource(int id);
    void moveSource(int id, int by);
    void addMenu(bool sound);
    void sourceMenu(int id);
    void chooseImage(const std::wstring& path = L"");
    bool writeLayer(int id, const Picture& p);
    void loadLayers();
    void chooseProgram(bool sound);
    void programFile(bool sound);
    void pickProgram(const std::wstring& path, const std::wstring& name, bool sound);
    void ask(const std::wstring& title, const std::wstring& text, const std::wstring& button, std::function<void(std::wstring)> then);
    void volume(int id, float v, bool done);
    void look();
    bool live() const { return live_ && view_ == Studio; }
    bool covered();
    ID2D1Bitmap* iconOf(const std::wstring& path);
    Icon glyph(const Source& s);

    // Blur (blurpage.cpp)
    void blurPage(Box b);
    void blurPicture(Box b);
    void blurOptions(Box b);
    void blurQueue(Box b);
    void working(Box pic, const BlurJob& j, float size, int id);  // the clip dims, the logo turns and the percentage counts up
    const BlurJob* jobFor(const std::wstring& path);
    void openBlur(ItemPtr i);
    void wantPreview();
    void askPreview();
    void loadPreview(bool ok);
    void refreshJobs();
    void enqueueBlur(ItemPtr which = nullptr, bool quiet = false);
    ItemPtr blurItem();

    struct ScreenChoice {
        std::wstring device, name;
        RECT r{};
        bool primary = false, taken = false;
        int hz = 0, number = 0;
        HMONITOR monitor = nullptr;
        ComPtr<ID2D1Bitmap> shot;
    };
    // Screens (studio.cpp)
    void chooseScreen();
    void drawPicker(Box all, float e);
    std::function<void(const ScreenChoice&)> screenAdd_;

    // Menus and panels that go over everything else
    void popup(std::vector<MenuItem> items, float x = -1, float y = -1);
    void drawPopup(Box all);
    void drawSheet(Box all);
    void closeSheet();
    bool modal() const { return sheet_ != NoSheet || !menu_.empty() || welcome_ >= 0; }

    HINSTANCE inst_ = nullptr;
    HWND wnd_ = nullptr, search_ = nullptr, name_ = nullptr, field_ = nullptr;
    HFONT fSearch_ = nullptr, fName_ = nullptr, fField_ = nullptr;
    HBRUSH bPanel_ = nullptr, bRaised_ = nullptr, bWin_ = nullptr;
    Canvas c_;
    Worker work_;
    Settings set_;
    std::wstring root_, status_;
    HANDLE watch_ = nullptr;
    int64_t rescanAt_ = 0;

    std::vector<ItemPtr> items_;
    std::map<std::wstring, size_t> games_;
    View view_ = Studio;
    std::wstring game_, query_;
    float scroll_ = 0, scrollTo_ = 0, scrollMax_ = 0, backScroll_ = 0;
    View backView_ = All;

    std::vector<Hit> hits_;
    int hover_ = 0, pressed_ = 0;
    float mx_ = -1, my_ = -1, downX_ = 0, downY_ = 0;
    std::function<void(float, float, int)> drag_;
    std::function<void()> downClick_;
    std::wstring downFile_;
    std::map<int, float> anim_;
    bool moving_ = false, dirty_ = true, quit_ = false, binding_ = false, busy_ = false, painting_ = false;
    bool keyBad_ = false, boot_ = false;
    int64_t last_ = 0, entered_ = 0, booted_ = 0;
    float intro_ = -1;       // seconds into the opening animation, or -1
    int frameHot_ = 0;       // which of the window's own buttons is under the mouse
    float dt_ = 0;
    uint64_t frame_ = 0;

    ItemPtr clip_;
    Player player_;
    double a_ = 0, b_ = 0;
    bool resume_ = false;
    std::vector<ComPtr<ID2D1Bitmap>> strip_;
    int stripSerial_ = 0;
    float vidW_ = 0, vidH_ = 0;

    ItemPtr over_;            // card under the mouse
    int64_t overSince_ = 0;
    bool preview_ = false;

    std::wstring toast_, toastLabel_, toastSub_;
    std::function<void()> undo_;
    int64_t toastUntil_ = 0;
    std::vector<ItemPtr> removed_;  // hidden now, gone from the disk when the message goes

    Prefs prefs_;
    std::set<std::wstring> selected_;
    std::wstring anchor_;           // where a Shift+click range starts
    int welcome_ = -1, welcomeWhat_ = 0;  // step of the first-time panel, or -1
    int64_t welcomeAt_ = 0;
    std::shared_ptr<UpdateState> update_ = std::make_shared<UpdateState>();
    UsageMeter usage_;
    Usage usageNow_;
    std::shared_ptr<MicTest> mic_;
    int micFor_ = 0;                // the sound source being tested
    int64_t micAt_ = 0;
    int tipId_ = 0;
    int64_t tipSince_ = 0;
    bool blurManual_ = false, scrollToEnd_ = false;
    std::map<int, std::pair<float, int64_t>> peakHold_;  // highest level lately, per sound, and when
    std::wstring openWhenSeen_;

    Live* live_ = nullptr;
    LONG shotSeen_ = -1;
    ComPtr<ID2D1Bitmap> picture_;             // the last live picture
    float pictureAspect_ = 16 / 9.f;
    std::map<int, ComPtr<ID2D1Bitmap>> layer_;
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> icons_;
    std::set<std::wstring> openNow_;          // programs with a window, by exeKey
    std::set<std::wstring> screensNow_;       // screens plugged in, by their Windows name
    std::map<int, float> level_;
    std::map<int, std::wstring> soundLabels_;  // device names, asked for once a second rather than on every frame
    int chosen_ = 0;
    float listScroll_ = 0, listMax_ = 0;                          // the source being edited on the stage
    float grabX_ = 0, grabY_ = 0;
    int64_t savedAt_ = 0, flash_ = 0;
    bool unsaved_ = false, covered_ = false;

    std::vector<MenuItem> menu_;
    float menuX_ = 0, menuY_ = 0;
    int menuSel_ = -1;
    int64_t menuAt_ = 0;
    enum Sheet { NoSheet, Programs, SoundPrograms, Ask, Screens, ClipPick } sheet_ = NoSheet;
    int64_t sheetAt_ = 0;
    std::vector<Choice> choices_;
    int choicesSerial_ = 0;
    float sheetScroll_ = 0, sheetMax_ = 0;
    std::wstring askTitle_, askButton_;
    std::function<void(std::wstring)> askThen_;
    std::vector<ScreenChoice> screens_;

    std::wstring blurPath_;
    double blurAt_ = -1;
    ComPtr<ID2D1Bitmap> before_, after_;
    float split_ = .5f, previewAspect_ = 16 / 9.f;
    std::wstring shownKey_, askedKey_;
    int64_t previewDue_ = 0, previewSince_ = 0;
    bool previewBusy_ = false, previewFailed_ = false;
    std::vector<BlurJob> jobs_;
    std::set<std::wstring> doneSeen_;
    std::thread shots_;
    std::atomic<bool> shotsStop_{false};
};

inline int idOf(int group, int n = 0) { return group * 10000 + n + 1; }
uint32_t mixColor(uint32_t a, uint32_t b, float t);

}  // namespace ui
