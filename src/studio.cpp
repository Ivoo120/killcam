// The studio: what goes into a clip, live. Picture, sources, sounds and the button.
#include "ui.h"

#include <commdlg.h>

namespace ui {

// ------------------------------------------------------------ what there is

Icon Gallery::glyph(const Source& s) {
    switch (s.kind) {
        case Source::Auto: case Source::GameSound: return IPad;
        case Source::AppSound: return exeKey(s.what) == L"discord.exe" ? IChat : IWindow;
        case Source::App: return IWindow;
        case Source::Screen: return IScreen;
        case Source::Image: return IPhoto;
        case Source::Text: return IText;
        case Source::Mic: return IMic;
        case Source::PcSound: return IHeadphones;
        default: return ISpeaker;
    }
}

ID2D1Bitmap* Gallery::iconOf(const std::wstring& path) {
    auto [it, fresh] = icons_.try_emplace(path);
    if (fresh) it->second = c_.bitmap(programIcon(path), true);
    return it->second.Get();
}

// Tells the recorder that someone is watching, and picks up what it has to show.
void Gallery::look() {
    if (!live_) return;
    live_->wanted = covered_ ? 0 : now100() + kSecond * 3 / 2;
    LONG n = live_->shot;
    if (n != shotSeen_ && live_->source) {
        int k = n & 1, w = live_->w[k], h = live_->h[k];
        if (w > 1 && h > 1 && w <= kPreviewW && h <= kPreviewH) {
            c_.refresh(picture_, live_->pixels[k], w, h);
            pictureAspect_ = (float)w / h;
        }
        shotSeen_ = n;
    }
    if (!live_->source) picture_.Reset();
}

// True when none of the window can be seen, so there is no point in drawing it.
bool Gallery::covered() {
    if (GetForegroundWindow() == wnd_) return false;
    RECT r;
    GetWindowRect(wnd_, &r);
    for (int i = 0; i < 9; i++) {
        POINT p{r.left + (r.right - r.left) * (1 + 4 * (i % 3)) / 10, r.top + (r.bottom - r.top) * (1 + 4 * (i / 3)) / 10};
        if (GetAncestor(WindowFromPoint(p), GA_ROOT) == wnd_) return false;
    }
    return true;
}

// ------------------------------------------------------------ changing it

void Gallery::addSource(Source s, const std::wstring& said) {
    s.id = set_.newId();
    auto& v = set_.sources;
    if (s.isSound()) v.push_back(s);
    else {  // the newest goes first among its own: it is the one the user wants now
        auto at = v.begin();
        if (s.isCapture()) while (at != v.end() && at->isLayer()) ++at;
        if (s.kind == Source::Screen) while (at != v.end() && at->isCapture() && at->kind != Source::Screen) ++at;  // above the other screens, or it would never be the one in front
        v.insert(at, s);
        if (s.isLayer()) chosen_ = s.id;
    }
    changed();
    if (!said.empty()) toast(said);
}

void Gallery::removeSource(int id) {
    Source* s = set_.find(id);
    if (!s) return;
    auto before = set_.sources;
    std::wstring name = s->name;
    std::erase_if(set_.sources, [&](const Source& x) { return x.id == id; });
    if (chosen_ == id) chosen_ = 0;
    changed();
    toast(L"Sacaste “" + name + L"”", [this, before] {
        set_.sources = before;
        toastUntil_ = 0;
        undo_ = nullptr;
        changed();
    });
}

void Gallery::moveSource(int id, int by) {
    auto& v = set_.sources;
    for (int i = 0; i < (int)v.size(); i++) if (v[i].id == id) {
        int j = i + by;
        auto kin = [&](int k) { return v[k].isLayer() == v[i].isLayer() && v[k].isSound() == v[i].isSound(); };
        while (j >= 0 && j < (int)v.size() && !kin(j)) j += by;
        if (j >= 0 && j < (int)v.size()) std::swap(v[i], v[j]);
        break;
    }
    changed();
}

void Gallery::volume(int id, float v, bool done) {
    Source* s = set_.find(id);
    if (!s) return;
    v = std::clamp(v, 0.f, 1.5f);
    if (std::abs(v - 1) < .025f) v = 1;
    if (v > 0) s->on = true;
    s->volume = v;
    // The file is written at most ten times per second while the dial turns.
    if (done || now100() - savedAt_ > kSecond / 10) {
        savedAt_ = now100();
        unsaved_ = false;
        changed();
    } else unsaved_ = true;
    dirty();
}

bool Gallery::writeLayer(int id, const Picture& p) {
    if (!p.width) return false;
    FILE* f = _wfopen(layerFile(id).c_str(), L"wb");
    if (!f) return false;
    int32_t d[2] = {p.width, p.height};
    bool ok = fwrite(d, 4, 2, f) == 2 && fwrite(p.bgra.data(), 4, p.bgra.size(), f) == p.bgra.size();
    fclose(f);
    layer_[id] = c_.bitmap(p, true);
    return ok;
}

void Gallery::loadLayers() {
    layer_.clear();
    for (auto& s : set_.sources) if (s.isLayer()) {
        Picture p = s.kind == Source::Text ? c_.words(s.what) : Picture{};
        if (s.kind == Source::Image) {
            if (FILE* f = _wfopen(layerFile(s.id).c_str(), L"rb")) {
                int32_t d[2] = {};
                if (fread(d, 4, 2, f) == 2 && d[0] > 0 && d[1] > 0 && d[0] <= 4096 && d[1] <= 4096) {
                    p.bgra.resize((size_t)d[0] * d[1]);
                    if (fread(p.bgra.data(), 4, p.bgra.size(), f) == p.bgra.size()) p.width = d[0], p.height = d[1];
                }
                fclose(f);
            }
        }
        layer_[s.id] = c_.bitmap(p, true);
    }
}

void Gallery::chooseImage(const std::wstring& given) {
    wchar_t f[1024] = L"";
    if (given.empty()) {
        OPENFILENAMEW o{};
        o.lStructSize = sizeof o;
        o.hwndOwner = wnd_;
        o.lpstrFilter = L"Imágenes\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif;*.ico\0";
        o.lpstrFile = f;
        o.nMaxFile = 1024;
        o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
        if (!GetOpenFileNameW(&o)) return;
    }
    std::wstring path = given.empty() ? f : given;
    Picture p = readImage(path, 1280);
    if (!p.width) {
        toast(L"No pude leer esa imagen. Probá con un PNG o un JPG.");
        return;
    }
    Source s;
    s.kind = Source::Image;
    s.what = path;
    size_t a = path.find_last_of(L'\\') + 1, b = path.find_last_of(L'.');
    s.name = path.substr(a, b == std::wstring::npos || b < a ? std::wstring::npos : b - a);
    s.w = std::min(.22f, .5f * 9 / 16 * p.width / p.height);  // never taller than half the picture
    writeLayer(set_.newId(), p);
    addSource(s, L"Imagen agregada. Arrastrala para ubicarla.");
}

void Gallery::pickProgram(const std::wstring& path, const std::wstring& name, bool sound) {
    closeSheet();
    Source s;
    s.kind = sound ? Source::AppSound : Source::App;
    s.what = path;
    s.name = name;
    for (auto& o : set_.sources) if (o.kind == s.kind && exeKey(o.what) == exeKey(path)) {
        o.on = true;
        changed();
        toast(L"“" + o.name + L"” ya estaba en la lista");
        return;
    }
    std::erase(set_.never, exeKey(path));
    addSource(s, sound ? L"" : L"Listo. Pasate a " + name + L" y empieza a grabar solo.");
}

void Gallery::programFile(bool sound) {
    wchar_t f[1024] = L"";
    OPENFILENAMEW o{};
    o.lStructSize = sizeof o;
    o.hwndOwner = wnd_;
    o.lpstrFilter = L"Programas\0*.exe\0";
    o.lpstrFile = f;
    o.nMaxFile = 1024;
    o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&o)) pickProgram(f, programName(f), sound);
}

// Opens the panel with what is running. Still pictures of the windows arrive one by one from another thread.
void Gallery::chooseProgram(bool sound) {
    shotsStop_ = true;
    if (shots_.joinable()) shots_.join();
    shotsStop_ = false;
    choices_.clear();
    int serial = ++choicesSerial_;
    std::set<std::wstring> seen;
    if (sound) for (auto& a : listSoundApps()) if (seen.insert(exeKey(a.what)).second && exeKey(a.what).rfind(L"killcam", 0)) choices_.push_back({a.what, a.name, L"Tiene sonido abierto"});
    std::vector<HWND> windows;
    for (auto& a : openWindows()) {
        if (!seen.insert(a.exe).second || a.exe == L"explorer.exe") continue;
        choices_.push_back({a.path, programName(a.path), a.title, a.window});
        windows.push_back(a.window);
    }
    sheet_ = sound ? SoundPrograms : Programs;
    sheetAt_ = now100();
    sheetScroll_ = 0;
    SetFocus(wnd_);
    dirty();
    if (sound) return;
    shots_ = std::thread([this, windows, serial, to = wnd_] {
        for (HWND w : windows) {
            RECT r;
            if (shotsStop_) return;
            if (IsHungAppWindow(w) || IsIconic(w) || !GetWindowRect(w, &r) || r.right - r.left < 50 || r.bottom - r.top < 50) continue;
            int W = r.right - r.left, H = r.bottom - r.top;
            HDC s = GetDC(nullptr), d = CreateCompatibleDC(s);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth = W;
            bi.bmiHeader.biHeight = -H;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            uint32_t* px = nullptr;
            HBITMAP b = CreateDIBSection(d, &bi, DIB_RGB_COLORS, (void**)&px, nullptr, 0);
            auto* o = new Shot{w, serial, {}};
            if (b) {
                HGDIOBJ old = SelectObject(d, b);
                if (PrintWindow(w, d, 2)) {  // 2: also what the graphics card drew
                    GdiFlush();
                    const int tw = 400, th = 225;
                    o->pic.width = tw;
                    o->pic.height = th;
                    o->pic.bgra.resize(tw * th);
                    double k = std::min((double)W / tw, (double)H / th);
                    uint64_t light = 0;
                    for (int y = 0; y < th; y++) for (int x = 0; x < tw; x++) {  // the average of each little square
                        int x0 = (int)((W - tw * k) / 2 + x * k), y0 = (int)(y * k), n = std::max(1, (int)k), c[3] = {}, m = 0;
                        for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) {
                            int sx = std::clamp(x0 + i, 0, W - 1), sy = std::clamp(y0 + j, 0, H - 1);
                            uint32_t v = px[(size_t)sy * W + sx];
                            for (int q = 0; q < 3; q++) c[q] += v >> (q * 8) & 255;
                            m++;
                        }
                        o->pic.bgra[y * tw + x] = 0xFF000000 | c[2] / m << 16 | c[1] / m << 8 | c[0] / m;
                        light += c[0] + c[1] + c[2];
                    }
                    if (light < 1000) o->pic = {};  // some games only give black: their icon says more
                }
                SelectObject(d, old);
                DeleteObject(b);
            }
            DeleteDC(d);
            ReleaseDC(nullptr, s);
            if (!o->pic.width || !PostMessageW(to, WM_SHOT, 0, (LPARAM)o)) delete o;
        }
    });
}

void Gallery::ask(const std::wstring& title, const std::wstring& text, const std::wstring& button, std::function<void(std::wstring)> then) {
    sheet_ = Ask;
    sheetAt_ = now100();
    askTitle_ = title;
    askButton_ = button;
    askThen_ = std::move(then);
    SetWindowTextW(field_, text.c_str());
    paint();  // puts the field in its place, so it can have the keyboard
    SetFocus(field_);
    SendMessageW(field_, EM_SETSEL, 0, -1);
}

void Gallery::closeSheet() {
    sheet_ = NoSheet;
    askThen_ = nullptr;
    choicesSerial_++;
    choices_.clear();
    place(field_, {}, false);
    dirty();
}

// ------------------------------------------------------------ screens

static int screenNumber(const std::wstring& device) {  // "\\.\DISPLAY2" is the one Windows calls 2
    size_t i = device.find_last_not_of(L"0123456789");
    return i + 1 < device.size() ? _wtoi(device.c_str() + i + 1) : 0;
}

// Every screen, as Windows numbers them. With only one there is nothing to choose.
void Gallery::chooseScreen() {
    screens_.clear();
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT, LPARAM p) -> BOOL {
        MONITORINFOEXW i{};
        i.cbSize = sizeof i;
        if (!GetMonitorInfoW(h, &i)) return TRUE;
        ScreenChoice c;
        c.device = i.szDevice;
        c.r = i.rcMonitor;
        c.primary = i.dwFlags & MONITORINFOF_PRIMARY;
        c.monitor = h;
        c.number = screenNumber(c.device);
        DEVMODEW d{};
        d.dmSize = sizeof d;
        if (EnumDisplaySettingsW(i.szDevice, ENUM_CURRENT_SETTINGS, &d)) c.hz = d.dmDisplayFrequency;
        ((std::vector<ScreenChoice>*)p)->push_back(c);
        return TRUE;
    }, (LPARAM)&screens_);
    std::sort(screens_.begin(), screens_.end(), [](auto& a, auto& b) { return a.r.left != b.r.left ? a.r.left < b.r.left : a.number < b.number; });
    for (auto& c : screens_) {
        c.name = screens_.size() > 1 ? L"Pantalla " + std::to_wstring(c.number ? c.number : 1) : L"Escritorio";
        c.taken = std::any_of(set_.sources.begin(), set_.sources.end(), [&](const Source& s) { return s.kind == Source::Screen && s.what == c.device; });
    }
    auto add = [this](const ScreenChoice& c) {
        Source s;
        s.kind = Source::Screen;
        s.what = c.device;
        s.name = screens_.size() > 1 ? L"Escritorio, " + c.name : L"Escritorio";
        addSource(s, L"Listo. Se graba todo lo que se ve en " + (screens_.size() > 1 ? L"la " + lower(c.name.substr(0, 1)) + c.name.substr(1) : std::wstring(L"tu pantalla")) + L" cuando no tengas adelante otra fuente.");
    };
    if (screens_.size() == 1) {
        if (screens_[0].taken) toast(L"El escritorio ya está en la lista");
        else add(screens_[0]);
        return;
    }
    sheet_ = Screens;
    sheetAt_ = now100();
    int serial = ++choicesSerial_;
    std::vector<RECT> rects;
    for (auto& c : screens_) rects.push_back(c.r);
    shotsStop_ = true;
    if (shots_.joinable()) shots_.join();
    shotsStop_ = false;
    // A still picture of each screen, so it is obvious which is which.
    shots_ = std::thread([this, rects, serial, to = wnd_] {
        for (size_t k = 0; k < rects.size() && !shotsStop_; k++) {
            const RECT& r = rects[k];
            int W = r.right - r.left, H = r.bottom - r.top, tw = 480, th = std::max(1, tw * H / std::max(1, W));
            HDC s = GetDC(nullptr), d = CreateCompatibleDC(s);
            HBITMAP b = CreateCompatibleBitmap(s, tw, th);
            HGDIOBJ old = SelectObject(d, b);
            SetStretchBltMode(d, HALFTONE);
            StretchBlt(d, 0, 0, tw, th, s, r.left, r.top, W, H, SRCCOPY | CAPTUREBLT);
            auto* o = new Shot{(HWND)(intptr_t)(k + 1), serial, {}};
            o->pic.width = tw;
            o->pic.height = th;
            o->pic.bgra.resize((size_t)tw * th);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth = tw;
            bi.bmiHeader.biHeight = -th;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            SelectObject(d, old);
            if (!GetDIBits(d, b, 0, th, o->pic.bgra.data(), &bi, DIB_RGB_COLORS)) o->pic = {};
            for (auto& p : o->pic.bgra) p |= 0xFF000000;
            DeleteObject(b);
            DeleteDC(d);
            ReleaseDC(nullptr, s);
            if (!o->pic.width || !PostMessageW(to, WM_SHOT, 1, (LPARAM)o)) delete o;
        }
    });
    dirty();
    // The choice is made in drawSheet; this keeps `add` for it.
    screenAdd_ = add;
}

// ------------------------------------------------------------ menus

void Gallery::addMenu(bool sound) {
    std::vector<MenuItem> m;
    auto has = [&](Source::Kind k) { return std::any_of(set_.sources.begin(), set_.sources.end(), [&](const Source& s) { return s.kind == k; }); };
    auto simple = [&](Source::Kind k, const wchar_t* name, const std::wstring& what = L"") {
        return [this, k, n = std::wstring(name), what] {
            Source s;
            s.kind = k;
            s.name = n;
            s.what = what;
            addSource(s, L"");
        };
    };
    if (!sound) {
        m.push_back({L"Aplicación o juego", IWindow, [this] { chooseProgram(false); }});
        if (!has(Source::Auto)) m.push_back({L"Cualquier juego", IPad, simple(Source::Auto, L"Cualquier juego"), false, L"Lo detecta solo"});
        int screens = GetSystemMetrics(SM_CMONITORS);
        m.push_back({L"Escritorio", IScreen, [this] { chooseScreen(); }, false, screens > 1 ? std::to_wstring(screens) + L" pantallas" : L"Toda la pantalla"});
        m.push_back({L""});
        m.push_back({L"Imagen", IPhoto, [this] { chooseImage(); }, false, L"Un logo, un marco"});
        m.push_back({L"Texto", IText, [this] {
            ask(L"¿Qué tiene que decir?", L"", L"Agregar", [this](std::wstring t) {
                Picture p = c_.words(t);
                Source s;
                s.kind = Source::Text;
                s.name = s.what = t;
                s.w = p.width ? std::clamp(.075f * 9 / 16 * p.width / p.height, .05f, .6f) : .2f;
                writeLayer(set_.newId(), p);
                addSource(s, L"Texto agregado. Arrastralo para ubicarlo.");
            });
        }});
    } else {
        size_t n = std::count_if(set_.sources.begin(), set_.sources.end(), [](const Source& s) { return s.isSound(); });
        if (n >= kMaxSounds) {
            toast(L"Se pueden grabar hasta seis sonidos a la vez. Sacá uno para agregar otro.");
            return;
        }
        auto has2 = [&](Source::Kind k, const std::wstring& what) { return std::any_of(set_.sources.begin(), set_.sources.end(), [&](const Source& s) { return s.kind == k && s.what == what; }); };
        for (auto& d : listMics())
            if (!has2(Source::Mic, d.what)) m.push_back({d.name, IMic, simple(Source::Mic, L"", d.what), false, L"Micrófono"});
        if (!has2(Source::Mic, L"")) m.push_back({L"El micrófono que use Windows", IMic, simple(Source::Mic, L"")});
        m.push_back({L""});
        // Everything that comes out of a pair of headphones or speakers, including Discord and the game.
        for (auto& d : listOutputs())
            if (!has2(Source::PcSound, d.what)) m.push_back({d.name, d.headphones ? IHeadphones : ISpeaker, simple(Source::PcSound, L"", d.what), false, d.headphones ? L"Auriculares" : L"Parlantes"});
        m.push_back({L""});
        m.push_back({L"Sonido de una aplicación", IWindow, [this] { chooseProgram(true); }});
        if (!has(Source::GameSound)) m.push_back({L"Sonido del juego", IPad, simple(Source::GameSound, L"Juego")});
    }
    popup(m);
}

void Gallery::sourceMenu(int id) {
    Source* s = set_.find(id);
    if (!s) return;
    chosen_ = s->isLayer() ? id : chosen_;
    std::vector<MenuItem> m;
    auto edit = [this, id](std::function<void(Source&)> f) {
        return [this, id, f] {
            if (Source* s = set_.find(id)) {
                f(*s);
                changed();
            }
        };
    };
    bool on = s->on;
    if (s->isSound()) m.push_back({on ? L"Silenciar" : L"Escuchar", on ? IMute : ISpeaker, edit([](Source& x) { x.on = !x.on; })});
    else m.push_back({s->isLayer() ? (on ? L"Ocultar" : L"Mostrar") : (on ? L"No grabar por ahora" : L"Volver a grabar"), on ? IEyeOff : IEye, edit([](Source& x) { x.on = !x.on; })});
    if (s->isSound()) m.push_back({L"Volumen al 100%", ICheck, edit([](Source& x) { x.volume = 1; x.on = true; })});
    if (s->kind == Source::Mic) m.push_back({L"Probar micrófono", IPlay, [this, id] { startMicTest(id); }, false, L"3 s"});
    if (s->kind == Source::Mic) for (auto& d : listMics()) if (d.what != s->what) m.push_back({L"Usar " + d.name, IMic, edit([d](Source& x) { x.what = d.what; })});
    if (s->kind == Source::PcSound) for (auto& d : listOutputs()) if (d.what != s->what) m.push_back({L"Usar " + d.name, d.headphones ? IHeadphones : ISpeaker, edit([d](Source& x) { x.what = d.what; })});
    if (s->kind == Source::Text) m.push_back({L"Cambiar el texto", IPencil, [this, id, was = s->what] {
        ask(L"¿Qué tiene que decir?", was, L"Guardar", [this, id](std::wstring t) {
            Source* s = set_.find(id);
            if (!s) return;
            Picture p = c_.words(t);
            D2D1_SIZE_F old = layer_[id] ? layer_[id]->GetSize() : D2D1_SIZE_F{1, 1};
            if (p.width) s->w = std::clamp(s->w * p.width / old.width, .02f, 1.f);  // same height of letters
            if (s->name == s->what) s->name = t;
            s->what = t;
            writeLayer(id, p);
            changed();
        });
    }});
    m.push_back({L"Cambiar el nombre", IPencil, [this, id, was = s->name] {
        ask(L"¿Cómo se llama?", was, L"Guardar", [this, id](std::wstring t) {
            if (Source* s = set_.find(id)) {
                s->name = t;
                changed();
            }
        });
    }});
    if (s->isLayer()) {
        m.push_back({L""});
        struct Spot { const wchar_t* name; bool right, low; };
        float aspect = 1;
        if (layer_[id]) aspect = layer_[id]->GetSize().height / layer_[id]->GetSize().width;
        float h = s->w * aspect * pictureAspect_;
        for (Spot p : {Spot{L"Arriba a la izquierda", false, false}, {L"Arriba a la derecha", true, false}, {L"Abajo a la izquierda", false, true}, {L"Abajo a la derecha", true, true}})
            m.push_back({p.name, ICorner, edit([p, h](Source& x) {
                x.x = p.right ? 1 - x.w - .025f : .025f;
                x.y = p.low ? 1 - h - .04f : .04f;
            })});
        m.push_back({L""});
        for (int o : {100, 70, 40}) if (std::lround(s->opacity * 100) != o) m.push_back({L"Opacidad al " + std::to_wstring(o) + L"%", IEye, edit([o](Source& x) { x.opacity = o / 100.f; })});
    }
    if (!s->isSound()) {
        auto& v = set_.sources;
        auto kin = [&](const Source& x) { return x.isLayer() == s->isLayer() && !x.isSound(); };
        size_t count = std::count_if(v.begin(), v.end(), kin);
        if (count > 1) {
            m.push_back({L""});
            if (std::find_if(v.begin(), v.end(), kin)->id != id) m.push_back({L"Subir", IUp, [this, id] { moveSource(id, -1); }});
            if (std::find_if(v.rbegin(), v.rend(), kin)->id != id) m.push_back({L"Bajar", IDown, [this, id] { moveSource(id, 1); }});
        }
    }
    m.push_back({L""});
    m.push_back({L"Sacar", ITrash, [this, id] { removeSource(id); }, true});
    popup(m);
}

void Gallery::popup(std::vector<MenuItem> items, float x, float y) {
    while (!items.empty() && !items.front().act) items.erase(items.begin());
    menu_ = std::move(items);
    menuX_ = x < 0 ? mx_ : x;
    menuY_ = y < 0 ? my_ : y;
    menuSel_ = -1;
    menuAt_ = now100();
    dirty();
}

void Gallery::drawPopup(Box all) {
    if (menu_.empty()) return;
    float w = 190, h = 16;
    for (auto& m : menu_) {
        w = std::max(w, c_.measure(m.label, {14, 500}) + 78 + (m.note.empty() ? 0 : c_.measure(m.note, {12.5f}) + 24));
        h += m.act ? 38 : 13;
    }
    w = std::min(w, all.w - 20);
    float t = std::clamp((now100() - menuAt_) / 1.4e6f, 0.f, 1.f), e = 1 - std::pow(1 - t, 3.f);
    if (t < 1) moving_ = true;
    Box b{std::clamp(menuX_ + 2, 10.f, std::max(10.f, all.w - w - 10)), std::clamp(menuY_ + 2, 10.f, std::max(10.f, all.h - h - 10)), w, h};
    hits_.push_back({all, idOf(70), [this] { menu_.clear(); dirty(); }, nullptr, nullptr, (LPCWSTR)IDC_ARROW, L""});
    c_.fade(e);
    c_.move(0, (1 - e) * -6);
    for (int i = 4; i; i--) c_.fill(b.in(-i * 2.f), 0, 24 + i * 2.f, .22f);
    c_.fill(b, cRaised, 24);
    hit(b, idOf(71), [] {}, (LPCWSTR)IDC_ARROW);
    float y = b.y + 8;
    for (int i = 0; i < (int)menu_.size(); i++) {
        auto& m = menu_[i];
        if (!m.act) {
            c_.fill({b.x + 20, y + 6, w - 40, 1}, cLine2, 0, .7f);
            y += 13;
            continue;
        }
        Box r{b.x + 8, y, w - 16, 38};
        int id = idOf(72, i);
        if (hot(id)) menuSel_ = i;
        bool lit = menuSel_ == i;
        if (lit) c_.fill(r, m.danger ? cBad : cOn, 19);
        uint32_t ink = lit ? cBg : m.danger ? cBad : cInk;
        if (m.icon >= 0) c_.icon((Icon)m.icon, r.x + 13, r.y + 10, 18, ink, 2);
        float nw = m.note.empty() ? 0 : c_.measure(m.note, {12.5f}) + 4;
        c_.text(m.label, {r.x + 42, r.y, r.w - 56 - nw, 37}, {14, 500, ink});
        if (nw) c_.text(m.note, {r.right() - 16 - nw, r.y, nw, 37}, {12.5f, 400, lit ? 0x555555 : cMute, 2});
        auto f = m.act;
        hit(r, id, [this, f] {
            menu_.clear();
            paint();  // what comes next may be a Windows dialog, and the menu must be gone by then
            f();
        });
        y += 38;
    }
    c_.fade(1);
    c_.move(0, 0);
}

void Gallery::drawSheet(Box all) {
    if (sheet_ == NoSheet) return;
    float t = std::clamp((now100() - sheetAt_) / 3.2e6f, 0.f, 1.f), e = 1 - std::pow(1 - t, 4.f);
    if (t < 1) moving_ = true;
    c_.fill(all, cBg, 0, .72f * e);
    hits_.push_back({all, idOf(60), [this] { closeSheet(); }, nullptr, nullptr, (LPCWSTR)IDC_ARROW, L""});
    if (sheet_ == Screens || sheet_ == ClipPick) {
        drawPicker(all, e);
        return;
    }
    bool question = sheet_ == Ask, sound = sheet_ == SoundPrograms;
    float w = question ? 440 : std::min(860.f, all.w - 80), h = question ? 208 : all.h - 70;
    int cols = std::max(1, (int)((w - 40) / (sound ? 130 : 250)));
    float gap = sound ? 8 : 16, cw = (w - 60 - gap * (cols - 1)) / cols, ih = sound ? 76 : cw * 9 / 16, ch = ih + (sound ? 58 : 60);
    float total = std::max<size_t>(1, (choices_.size() + cols - 1) / cols) * ch + 8;
    if (!question) h = std::min(h, 92 + total + 72);
    Box b{std::round((all.w - w) / 2), std::round((all.h - h) / 2) + std::round((1 - e) * 18), w, h};
    c_.fade(e);
    c_.fill(b, cPanel, 32);
    hit(b, idOf(61), [] {}, (LPCWSTR)IDC_ARROW);
    round(b.right() - 40, b.y + 40, 18, IClose, idOf(62), [this] { closeSheet(); });
    c_.text(question ? askTitle_ : sound ? L"¿Qué querés escuchar?" : L"¿Qué querés clipear?", {b.x + 30, b.y + 22, w - 110, 36}, {question ? 17.f : 20.f, 600, cInk, 0, false, -.02f, true});
    if (question) {
        Box f{b.x + 26, b.y + 76, w - 52, 44};
        c_.fill(f, cRaised, 22);
        place(field_, {f.x + 20, f.y + 10, f.w - 40, 25}, menu_.empty() && t > .3f);
        float bw = c_.measure(askButton_, {13.5f, 600}) + 34;
        button(b.right() - 26 - bw, b.bottom() - 26 - 36, askButton_, -1, idOf(63), [this] { PostMessageW(wnd_, WM_EDITED, 1, 1); }, true);
        c_.fade(1);
        return;
    }
    c_.text(sound ? L"Cada aplicación va a su propia pista." : L"Elegí una ventana abierta. Se graba cuando la tengas adelante.", {b.x + 30, b.y + 56, w - 110, 22}, {14, 400, cMute});
    Box area{b.x + 20, b.y + 92, w - 40, h - 92 - 72};
    c_.clip(area);
    float y = area.y + 8 - sheetScroll_;
    for (size_t i = 0; i < choices_.size(); i++) {
        auto& c = choices_[i];
        Box k{area.x + 10 + (i % cols) * (cw + gap), y + (i / cols) * ch, cw, ch - 14};
        if (k.bottom() < area.y || k.y > area.bottom()) continue;
        int id = idOf(64, (int)i);
        float u = anim(id, hot(id) ? 1 : 0);
        ID2D1Bitmap* ic = iconOf(c.path);
        if (sound) {
            float cx = k.x + cw / 2, cy = k.y + 38;
            c_.circle(cx, cy, 36, mixColor(cRaised, cRaised2, u));
            if (u > 0) c_.arc(cx, cy, 36, 0, 1, cOn, 2, u);
            if (ic) c_.image(ic, {cx - 17, cy - 17, 34, 34}, 0);
            else c_.icon(IWindow, cx - 13, cy - 13, 26, cMute, 1.8f);
            c_.text(c.name, {k.x, k.y + 80, cw, 20}, {13.5f, 600, cInk, 1});
        } else {
            Box p{k.x, k.y, cw, ih};
            c_.fill(p, cRaised, 18);
            if (c.shot) c_.image(c.shot.Get(), p, 18);
            else if (ic) c_.image(ic, {p.x + p.w / 2 - 24, p.y + p.h / 2 - 24, 48, 48}, 0);
            else c_.icon(IWindow, p.x + p.w / 2 - 16, p.y + p.h / 2 - 16, 32, cDim, 1.6f);
            if (u > 0) c_.frame(p.in(-3), cOn, 21, 2, u);
            float tx = k.x + 4;
            if (ic) c_.image(ic, {tx, p.bottom() + 11, 20, 20}, 0), tx += 28;
            c_.text(c.name, {tx, p.bottom() + 6, k.right() - tx, 18}, {13.5f, 600});
            c_.text(c.title, {tx, p.bottom() + 23, k.right() - tx, 16}, {12, 400, cMute});
        }
        Box seen = k;
        if (seen.y < area.y) seen.h -= area.y - seen.y, seen.y = area.y;
        seen.h = std::min(seen.h, area.bottom() - seen.y);
        hit(seen, id, [this, p = c.path, n = c.name, sound] { pickProgram(p, n, sound); });
    }
    if (choices_.empty()) c_.text(L"No hay otras ventanas abiertas.", area, {14, 400, cMute, 1});
    c_.unclip();
    sheetMax_ = std::max(0.f, total - area.h);
    sheetScroll_ = std::min(sheetScroll_, sheetMax_);
    if (sheetMax_ > 0) {
        float th = std::max(36.f, area.h * area.h / total);
        c_.fill({b.right() - 14, area.y + (area.h - th) * sheetScroll_ / sheetMax_, 4, th}, cLine2, 2);
    }
    button(b.x + 26, b.bottom() - 26 - 36, L"No está abierto: buscar el .exe", IFolder, idOf(65), [this, sound] { programFile(sound); });
    c_.fade(1);
}

// The screens side by side, each as big as its resolution, or the clips to pick one for the blur.
void Gallery::drawPicker(Box all, float e) {
    bool screens = sheet_ == Screens;
    float w = std::min(screens ? 900.f : 980.f, all.w - 80), h = screens ? 430 : all.h - 70;
    Box b{std::round((all.w - w) / 2), std::round((all.h - h) / 2) + std::round((1 - e) * 18), w, h};
    c_.fade(e);
    c_.fill(b, cPanel, 32);
    hit(b, idOf(61), [] {}, (LPCWSTR)IDC_ARROW);
    round(b.right() - 40, b.y + 40, 18, IClose, idOf(62), [this] { closeSheet(); });
    c_.text(screens ? L"¿Qué pantalla querés clipear?" : L"¿Qué clip querés blurear?", {b.x + 30, b.y + 22, w - 110, 36}, {20, 600, cInk, 0, false, -.02f, true});
    c_.text(screens ? L"Se graba todo lo que se ve en ella, incluido lo que tengas abierto." : L"Los de 120 fps quedan más suaves.", {b.x + 30, b.y + 56, w - 110, 22}, {14, 400, cMute});
    Box area{b.x + 30, b.y + 100, w - 60, h - 130};
    if (screens) {
        float total = 0, gap = 24, tall = 1;
        for (auto& c : screens_) total += c.r.right - c.r.left, tall = std::max(tall, (float)(c.r.bottom - c.r.top));
        float k = std::min((area.w - gap * (screens_.size() - 1)) / total, (area.h - 70) / tall), x = area.x + (area.w - total * k - gap * (screens_.size() - 1)) / 2;
        for (size_t i = 0; i < screens_.size(); i++) {
            auto& c = screens_[i];
            float sw = (c.r.right - c.r.left) * k, sh = (c.r.bottom - c.r.top) * k;
            Box p{x, area.y + (area.h - 70 - sh) / 2, sw, sh};
            int id = idOf(66, (int)i);
            float u = anim(id, hot(id) && !c.taken ? 1 : 0);
            c_.fill(p, cRaised, 18);
            if (c.shot) c_.image(c.shot.Get(), p, 18, c.taken ? .35f : 1);
            if (u > 0) c_.frame(p.in(-4), cOn, 22, 2.5f, u);
            // The number, big and round, in the middle.
            c_.circle(p.x + p.w / 2, p.y + p.h / 2, 30, c.taken ? cRaised2 : cOn, .92f);
            c_.text(std::to_wstring(c.number ? c.number : (int)i + 1), {p.x + p.w / 2 - 30, p.y + p.h / 2 - 30, 60, 58}, {24, 600, c.taken ? cMute : cBg, 1, false, 0, true});
            std::wstring sub = std::to_wstring(c.r.right - c.r.left) + L" x " + std::to_wstring(c.r.bottom - c.r.top) + (c.hz > 1 ? L", " + std::to_wstring(c.hz) + L" Hz" : L"");
            if (c.primary) sub += L", principal";
            c_.text(c.taken ? c.name + L" (ya está)" : c.name, {p.x, p.bottom() + 12, p.w, 22}, {15, 600, c.taken ? cMute : cInk, 1});
            c_.text(sub, {p.x, p.bottom() + 34, p.w, 20}, {13, 400, cMute, 1});
            if (!c.taken) hit({p.x, p.y, p.w, p.h + 56}, id, [this, i] {
                auto c = screens_[i];
                auto add = screenAdd_;
                closeSheet();
                if (add) add(c);
            });
            x += sw + gap;
        }
        c_.fade(1);
        return;
    }
    c_.clip(area);
    int cols = std::max(1, (int)(area.w / 220));
    float gap = 16, cw = (area.w - gap * (cols - 1)) / cols, ih = cw * 9 / 16, ch = ih + 56;
    float y = area.y - sheetScroll_;
    std::vector<Work> want;
    for (size_t i = 0; i < items_.size(); i++) {
        auto& it = items_[i];
        Box k{area.x + (i % cols) * (cw + gap), y + (i / cols) * ch, cw, ch - 10};
        if (k.bottom() < area.y || k.y > area.bottom()) continue;
        int id = idOf(67, (int)i);
        float u = anim(id, hot(id) ? 1 : 0);
        Box p{k.x, k.y, cw, ih};
        c_.fill(p, cRaised, 16);
        if (it->thumb) c_.image(it->thumb.Get(), p, 16);
        else if (!it->failed) want.push_back({Work::Thumb, it->f.path, L"", 0, 0, 0, 0, 0, false, it->f.written});
        if (u > 0) c_.frame(p.in(-3), cOn, 19, 2, u);
        if (it->ready && it->info.fps > 90) {
            float bw = c_.measure(L"120 fps", {12, 600}) + 18;
            c_.fill({p.x + 8, p.bottom() - 32, bw, 24}, cOn, 12);
            c_.text(L"120 fps", {p.x + 8, p.bottom() - 32, bw, 23}, {12, 600, cBg, 1});
        }
        c_.text(it->f.title, {k.x + 4, p.bottom() + 6, cw - 8, 20}, {14, 600});
        c_.text(it->f.game + L", " + dayName(it->f.when), {k.x + 4, p.bottom() + 25, cw - 8, 18}, {12.5f, 400, cMute});
        Box seen = k;
        if (seen.y < area.y) seen.h -= area.y - seen.y, seen.y = area.y;
        seen.h = std::min(seen.h, area.bottom() - seen.y);
        hit(seen, id, [this, it] {
            closeSheet();
            openBlur(it);
        });
    }
    if (items_.empty()) c_.text(L"Todavía no hay clips.", area, {14, 400, cMute, 1});
    c_.unclip();
    work_.want(std::move(want));
    float total = ((items_.size() + cols - 1) / cols) * ch;
    sheetMax_ = std::max(0.f, total - area.h);
    sheetScroll_ = std::min(sheetScroll_, sheetMax_);
    c_.fade(1);
}

// ------------------------------------------------------------ the page

void Gallery::studio(Box b) {
    const float m = 16, gap = 14, side = std::clamp(b.w * .25f, 280.f, 340.f), low = 226;
    Box in{b.x + m, b.y + 2, b.w - m * 2, b.h - 2 - m};
    float left = in.w - side - gap, up = in.h - low - gap;
    arrive(0);
    stage({in.x, in.y, left, up});
    arrive(2);
    sourceList({in.x + left + gap, in.y, side, up});
    arrive(3);
    sounds({in.x, in.y + up + gap, left, low});
    arrive(4);
    clipDial({in.x + left + gap, in.y + up + gap, side, low});
    settle();
    scrollMax_ = 0;
}

void Gallery::stage(Box b) {
    c_.fill(b, cPanel, 22);
    // Right click on any empty part adds something.
    hits_.push_back({b, idOf(100), [this] { chosen_ = 0; dirty(); }, [this] { addMenu(false); }, nullptr, (LPCWSTR)IDC_ARROW, L""});
    Box room = b.in(0);
    float w = std::min(room.w, room.h * pictureAspect_), h = w / pictureAspect_;
    Box pic{std::round(room.x + (room.w - w) / 2), std::round(room.y + (room.h - h) / 2), std::round(w), std::round(h)};
    float R = pic.w > room.w - 40 || pic.h > room.h - 2 ? 28 : 0;
    if (pic.w < room.w - 1 && pic.w > room.w - 40) pic = Box{room.x, pic.y, room.w, pic.h};  // no thin strips at the sides
    int state = live_ ? (int)live_->state : -1;
    bool seen = picture_ && state != Live::Waiting && state != Live::Paused;
    float dim = anim(idOf(100, 1), seen && state == Live::Recording ? 1 : .14f, 8);
    if (seen) {
        c_.fill(pic, cBg, R);
        c_.image(picture_.Get(), pic, R, dim);
    }
    layersOnStage(pic);
    if (!seen || state != Live::Recording) stageMessage(b);
}

void Gallery::stageMessage(Box b) {
    int state = live_ ? (int)live_->state : -1;
    std::wstring title, text, name = live_ ? live_->name : L"";
    std::wstring waiting;
    bool any = false, automatic = false;
    for (auto& s : set_.sources) if (s.on && s.isCapture()) {
        any = true;
        if (s.kind == Source::Auto) automatic = true;
        else if (s.kind == Source::App && waiting.empty()) waiting = s.name;
    }
    bool pick = false, resume = false;
    if (state < 0) title = L"El grabador está cerrado", text = L"Cerrá esta ventana y abrí Killcam de nuevo.";
    else if (state == Live::Paused) title = L"Grabación en pausa", text = L"No se guarda nada hasta que la reanudes.", resume = true;
    else if (state == Live::Testing) title = L"Grabando una prueba";
    else if (state == Live::Problem) title = L"No puedo grabar " + name, text = live_->problem;
    else if (state == Live::Hidden) title = name + L" está tapado", text = L"Cuando lo tengas adelante sigue grabando. Lo anterior no se pierde.";
    else if (state == Live::Recording) title = L"Empezando a grabar " + name;
    else if (!waiting.empty()) title = L"Esperando a " + waiting, text = automatic ? L"También grabo cualquier otro juego que abras." : L"Cuando lo tengas adelante empieza a grabar solo.", pick = true;
    else if (any) title = L"Elegí qué clipear", text = L"Si abrís un juego lo detecto solo. También podés elegir una aplicación.", pick = true;
    else title = L"No hay nada para grabar", text = L"Agregá una aplicación, un juego o la pantalla.", pick = true;
    float total = 34 + (text.empty() ? 0 : 26) + (pick || resume ? 62 : 0), y = b.y + (b.h - total) / 2;
    Style st{21, 600, cInk, 1, false, -.02f, true};
    while (st.size > 14 && c_.measure(title, st) > b.w - 60) st.size -= 1;
    c_.text(title, {b.x + 20, y, b.w - 40, 34}, st);
    if (!text.empty()) c_.text(text, {b.x + 30, y + 36, b.w - 60, 24}, {14.5f, 400, state == Live::Problem ? cInk : cMute, 1});
    if (pick) {
        float bw = c_.measure(L"Elegir aplicación", {13.5f, 600}) + 58;
        button(std::round(b.x + (b.w - bw) / 2), y + 80, L"Elegir aplicación", IWindow, idOf(101), [this] { chooseProgram(false); }, true, 0, 42);
    }
    if (resume) {
        float bw = c_.measure(L"Reanudar", {13.5f, 600}) + 58;
        button(std::round(b.x + (b.w - bw) / 2), y + 80, L"Reanudar", IPlay, idOf(102), [] { if (HWND r = FindWindowW(kRecorderClass, nullptr)) PostMessageW(r, WM_COMMAND, C_PAUSE, 0); }, true, 0, 42);
    }
}

// Images and texts are drawn here, not by the recorder, so dragging one follows the mouse exactly.
void Gallery::layersOnStage(Box pic) {
    auto& v = set_.sources;
    c_.clip(pic);
    for (size_t i = v.size(); i--;) {
        Source& s = v[i];
        ID2D1Bitmap* b = s.isLayer() && s.on ? layer_[s.id].Get() : nullptr;
        if (!b) continue;
        D2D1_SIZE_F z = b->GetSize();
        Box l{pic.x + s.x * pic.w, pic.y + s.y * pic.h, s.w * pic.w, s.w * pic.w * z.height / z.width};
        c_.image(b, l, 0, s.opacity);
    }
    c_.unclip();
    for (size_t i = v.size(); i--;) {
        Source& s = v[i];
        ID2D1Bitmap* b = s.isLayer() && s.on ? layer_[s.id].Get() : nullptr;
        if (!b) continue;
        D2D1_SIZE_F z = b->GetSize();
        float ratio = z.height / z.width;
        Box l{pic.x + s.x * pic.w, pic.y + s.y * pic.h, s.w * pic.w, s.w * pic.w * ratio};
        int id = s.id, hid = idOf(110, id);
        bool on = chosen_ == id;
        Hit k{l, hid, nullptr, [this, id] { sourceMenu(id); }, nullptr, (LPCWSTR)IDC_SIZEALL, L""};
        k.drag = [this, id, pic, ratio](float x, float y, int phase) {
            Source* s = set_.find(id);
            if (!s) return;
            if (phase == 0) {
                chosen_ = id;
                grabX_ = x - s->x * pic.w;
                grabY_ = y - s->y * pic.h;
                return;
            }
            if (phase == 1) {
                float h = s->w * pic.w * ratio / pic.h, nx = (x - grabX_) / pic.w, ny = (y - grabY_) / pic.h;
                // It sticks to the margins and to the middle.
                auto stick = [](float& v, std::initializer_list<float> to, float within) { for (float t : to) if (std::abs(v - t) < within) { v = t; break; } };
                stick(nx, {.025f, .5f - s->w / 2, 1 - .025f - s->w}, 7 / pic.w);
                stick(ny, {.04f, .5f - h / 2, 1 - .04f - h}, 7 / pic.h);
                s->x = std::clamp(nx, -s->w * .8f, 1 - s->w * .2f);
                s->y = std::clamp(ny, -h * .8f, 1 - h * .2f);
                dirty();
            } else changed();
        };
        hits_.push_back(k);
        if (!on && !hot(hid)) continue;
        c_.frame(l.in(-2), cOn, 6, on ? 2.f : 1.5f, on ? 1 : .6f);
        if (!on) continue;
        for (int c = 0; c < 4; c++) {  // round handles at the corners
            bool right = c & 1, low = c & 2;
            float hx = right ? l.right() + 1 : l.x - 1, hy = low ? l.bottom() + 1 : l.y - 1;
            c_.circle(hx, hy, 7, cBg);
            c_.circle(hx, hy, 5.5f, cOn);
            Hit g{{hx - 11, hy - 11, 22, 22}, idOf(111, id * 4 + c), nullptr, nullptr, nullptr, right == low ? (LPCWSTR)IDC_SIZENWSE : (LPCWSTR)IDC_SIZENESW, L""};
            g.drag = [this, id, pic, ratio, right, low](float x, float, int phase) {
                Source* s = set_.find(id);
                if (!s) return;
                if (phase == 1) {
                    float edge = right ? s->x : s->x + s->w, at = (x - pic.x) / pic.w, w = std::clamp(right ? at - edge : edge - at, .02f, 1.5f);
                    float tall = pic.w * ratio / pic.h;
                    if (!right) s->x = edge - w;
                    if (!low) s->y += (s->w - w) * tall;
                    s->w = w;
                    dirty();
                } else if (phase == 2) changed();
            };
            hits_.push_back(g);
        }
    }
}

void Gallery::sourceList(Box b) {
    c_.fill(b, cPanel, 22);
    hits_.push_back({b, idOf(120), [this] { chosen_ = 0; dirty(); }, [this] { addMenu(false); }, nullptr, (LPCWSTR)IDC_ARROW, L""});
    c_.text(L"Fuentes", {b.x + 22, b.y + 14, b.w - 90, 34}, {15, 600, cInk, 0, false, -.01f, true});
    iconButton(b.right() - 52, b.y + 13, IPlus, idOf(121), [this] { addMenu(false); });
    Box area{b.x, b.y + 60, b.w, b.h - 70};
    listScroll_ = std::clamp(listScroll_, 0.f, listMax_);
    float y = area.y - listScroll_;
    Hit wheel{area, idOf(120, 1), [this] { chosen_ = 0; dirty(); }, [this] { addMenu(false); }, nullptr, (LPCWSTR)IDC_ARROW, L""};
    wheel.wheel = [this](int steps) { listScroll_ = std::clamp(listScroll_ - steps * 56.f, 0.f, listMax_); dirty(); };
    hits_.push_back(wheel);
    c_.clip(area);
    bool layers = std::any_of(set_.sources.begin(), set_.sources.end(), [](const Source& s) { return s.isLayer(); });
    for (int pass = 0; pass < 2; pass++) {
        if (layers) {
            if (pass) y += 8;
            c_.text(pass ? L"Se graba la primera que tengas adelante" : L"Encima del video", {b.x + 22, y, b.w - 40, 20}, {12.5f, 400, cDim});
            y += 26;
        }
        bool any = false;
        for (auto& s : set_.sources) {
            if (s.isSound() || s.isLayer() != (pass == 0)) continue;
            any = true;
            int id = s.id, hid = idOf(122, id);
            Box r{b.x + 8, y, b.w - 16, 54};
            y += 56;
            if (r.y > area.bottom() || r.bottom() < area.y) continue;
            bool now = live_ && live_->source == id, over = r.has(mx_, my_) && !modal();
            float t = anim(hid, over || (chosen_ == id) ? 1 : 0);
            if (t > 0) c_.fill(r, cRaised, 27, t);
            float cx = r.x + 27, cy = r.y + 27, a = s.on ? 1 : .4f;
            c_.circle(cx, cy, 19, mixColor(cRaised, cRaised2, t));
            if (now) c_.arc(cx, cy, 21.5f, 0, 1, cOn, 2);
            ID2D1Bitmap* ic = s.kind == Source::App ? iconOf(s.what) : s.kind == Source::Image ? layer_[id].Get() : nullptr;
            if (ic && s.kind == Source::App) c_.image(ic, {cx - 11, cy - 11, 22, 22}, 0, a);
            else if (ic) c_.image(ic, {cx - 19, cy - 19, 38, 38}, 19, a);
            else c_.icon(glyph(s), cx - 10, cy - 10, 20, s.on ? cInk : cDim, 1.9f);
            std::wstring sub;
            if (s.isLayer()) sub = !s.on ? L"Oculto" : s.kind == Source::Image ? L"Imagen" : L"Texto";
            else if (!s.on) sub = L"No se graba";
            else if (now) sub = live_->state == Live::Recording ? L"Grabando" + (s.kind == Source::Auto ? L" " + std::wstring(live_->name) : std::wstring()) : live_->state == Live::Hidden ? L"Tapado" : live_->state == Live::Problem ? L"Con un problema" : L"";
            else if (s.kind == Source::Auto) sub = L"Lo detecta solo";
            else if (s.kind == Source::Screen) sub = screensNow_.count(s.what) ? L"Cuando no hay otra cosa" : L"Pantalla desconectada";
            else sub = openNow_.count(exeKey(s.what)) ? L"Abierto" : L"Cerrado";
            float tw = r.w - 58 - 44;
            c_.text(s.name, {r.x + 56, r.y + 8, tw, 20}, {14.5f, 600, s.on ? cInk : cMute});
            c_.text(sub, {r.x + 56, r.y + 27, tw, 18}, {12.5f, 400, now && live_->state == Live::Recording ? cInk : cMute});
            Hit row{r, hid, [this, id] { chosen_ = chosen_ == id ? 0 : id; dirty(); }, [this, id] { sourceMenu(id); }, nullptr, (LPCWSTR)IDC_ARROW, L""};
            row.wheel = wheel.wheel;
            hits_.push_back(row);
            if (over || !s.on) iconButton(r.right() - 44, r.y + 9, s.on ? IEye : IEyeOff, idOf(123, id), [this, id] {
                if (Source* s = set_.find(id)) {
                    s->on = !s->on;
                    changed();
                }
            });
        }
        if (pass && !any) c_.text(L"Tocá el + para elegir qué grabar.", {b.x + 22, y, b.w - 44, 40}, {13.5f, 400, cMute});
    }
    c_.unclip();
    listMax_ = std::max(0.f, y + listScroll_ - area.bottom() + 8);
    if (listMax_ > 0) {
        float th = std::max(30.f, area.h * area.h / (area.h + listMax_));
        c_.fill({b.right() - 7, area.y + (area.h - th) * listScroll_ / listMax_, 3, th}, cLine2, 1.5f);
    }
}

void Gallery::sounds(Box b) {
    c_.fill(b, cPanel, 22);
    hits_.push_back({b, idOf(130), nullptr, [this] { addMenu(true); }, nullptr, (LPCWSTR)IDC_ARROW, L""});
    c_.text(L"Sonido", {b.x + 22, b.y + 14, 200, 34}, {15, 700, cInk, 0, false, -.01f});
    iconButton(b.right() - 52, b.y + 13, IPlus, idOf(131), [this] { addMenu(true); });
    std::vector<Source*> list;
    for (auto& s : set_.sources) if (s.isSound()) list.push_back(&s);
    if (list.empty()) {
        c_.text(L"Los clips van a salir sin sonido. Tocá el + para agregar el juego, una aplicación, tus auriculares o un micrófono.", {b.x + 40, b.y + 60, b.w - 80, b.h - 80}, {14, 400, cMute, 1, true});
        return;
    }
    // One row per sound, in two columns when there is room.
    int cols = b.w > 700 && list.size() > 1 ? 2 : 1, rows = ((int)list.size() + cols - 1) / cols;
    float top = b.y + 56, gap = 28, cw = (b.w - 44 - gap * (cols - 1)) / cols, rh = std::min(54.f, (b.bottom() - 12 - top) / rows);
    for (size_t i = 0; i < list.size(); i++) {
        int col = (int)i / rows, row = (int)i % rows;
        fader({b.x + 22 + col * (cw + gap), top + row * rh, cw, rh}, *list[i], (int)i);
    }
}

// A line that fills up to the volume, a round knob to drag, and under it the sound as it comes in.
void Gallery::fader(Box b, Source& s, int index) {
    const int id = s.id, hid = idOf(132, id), mid = idOf(133, id);
    float peak = 0;
    if (live_) for (auto& l : live_->level) if (l.id == id && now100() - l.time < kSecond / 5) peak = l.peak;
    bool testing = mic_ && micFor_ == id && (mic_->phase == MicTest::Listening || mic_->phase == MicTest::Playing);
    if (testing) peak = mic_->level * (mic_->phase == MicTest::Listening ? s.volume : 1);
    float want = peak > .001f && s.on ? std::clamp(1 + 20 * std::log10(peak) / 50, 0.f, 1.f) : 0, &lv = level_[id];  // decibels, so a normal voice already moves it
    lv = want > lv ? lv + (want - lv) * std::min(1.f, dt_ * 40) : std::max(want, lv - dt_ * 1.8f);
    if (lv > 0) moving_ = true;
    float cy = b.y + b.h / 2;
    // The button on the left mutes; its icon says what kind of sound it is.
    float mt = anim(mid, hot(mid) ? 1 : 0);
    c_.circle(b.x + 18, cy, 18, mixColor(cRaised, cRaised2, mt));
    ID2D1Bitmap* ic = s.kind == Source::AppSound ? iconOf(s.what) : nullptr;
    if (!s.on) c_.icon(s.kind == Source::Mic ? IMic : IMute, b.x + 9, cy - 9, 18, cDim, 2);
    else if (ic) c_.image(ic, {b.x + 7, cy - 11, 22, 22}, 0);
    else c_.icon(glyph(s), b.x + 9, cy - 9, 18, cInk, 2);
    if (!s.on && s.kind == Source::Mic) c_.line(b.x + 10, cy - 8, b.x + 26, cy + 8, cMute, 2);
    Hit m{{b.x, cy - 18, 36, 36}, mid, [this, id] {
        if (Source* s = set_.find(id)) {
            s->on = !s->on;
            if (s->on && s->volume < .02f) s->volume = 1;
            changed();
        }
    }, [this, id] { sourceMenu(id); }, nullptr, (LPCWSTR)IDC_HAND, L""};
    hits_.push_back(m);

    // The name of the device or program, and what kind of sound it is.
    float nx = b.x + 48, nw = std::clamp(b.w * .34f, 110.f, 190.f);
    std::wstring kind = s.kind == Source::Mic ? L"Micrófono" : s.kind == Source::PcSound ? L"Todo lo que suena ahí" : s.kind == Source::GameSound ? L"El juego que se graba" : s.kind == Source::AppSound ? L"Aplicación" : L"";
    c_.text(soundLabels_.count(id) ? soundLabels_[id] : s.name, {nx, cy - 19, nw, 20}, {14, 600, s.on ? cInk : cMute});
    if (testing) {
        int left = (int)std::ceil(3 * (1 - mic_->done));
        kind = mic_->phase == MicTest::Listening ? L"Hablá ahora, " + std::to_wstring(std::max(1, left)) + L" s" : L"Así te escuchan";
        moving_ = true;
    }
    float kw = c_.text(s.on || testing ? kind : L"Silenciado", {nx, cy + 1, nw, 18}, {12, 400, testing ? cInk : cMute});
    hits_.push_back({{nx, cy - 20, nw, 40}, idOf(135, id), nullptr, [this, id] { sourceMenu(id); }, nullptr, (LPCWSTR)IDC_ARROW, L""});
    if (s.kind == Source::Mic && !testing && kw + 58 < nw) {  // hear yourself before it counts
        int tid = idOf(136, id);
        float th = anim(tid, hot(tid) ? 1 : 0);
        Box tb{nx + kw + 8, cy + 1, 50, 18};
        c_.fill(tb, mixColor(cRaised2, 0x3A3A3Au, th), 9);
        c_.text(L"Probar", tb, {11.5f, 600, cInk, 1});
        hit(tb.in(-4, -6), tid, [this, id] { startMicTest(id); });
        tip(L"Graba 3 segundos y te los hace escuchar");
    }

    // The fader: 0 to 150%, with a small mark at 100%.
    float fx = nx + nw + 14, pw = 44, fw = b.right() - pw - fx - 8;
    if (fw < 40) return;
    bool over = hot(hid) || pressed_ == hid;
    float v = anim(idOf(134, id), s.on ? s.volume / 1.5f : 0, pressed_ == hid ? 60 : 14), t = anim(hid, over ? 1 : 0);
    float ly = cy - 4;
    c_.fill({fx, ly - 2, fw, 4}, cRaised2, 2);
    if (v > .003f) c_.fill({fx, ly - 2, fw * v, 4}, s.on ? cOn : cDim, 2);
    c_.fill({fx + fw / 1.5f - .75f, ly + 5, 1.5f, 4}, cDim, .75f);
    c_.circle(fx + fw * v, ly, 6.5f + 2 * t, s.on ? cOn : cMute);
    // What comes in right now, under the line: green while it is fine, white when it is too loud and will distort.
    // A small mark stays a moment at the highest point, so a short peak can be seen.
    auto& [hold, holdAt] = peakHold_[id];
    if (lv >= hold || now100() - holdAt > kSecond * 12 / 10) hold = lv, holdAt = now100();
    if (hold > .01f) moving_ = true;
    const float loud = .88f;  // about -6 dB
    c_.fill({fx, ly + 11, fw, 4}, cRaised, 2);
    if (lv > .01f) c_.fill({fx, ly + 11, fw * lv, 4}, lv > loud ? cOn : 0x3DDC84u, 2);
    if (hold > .03f) c_.fill({fx + fw * hold - 2, ly + 11, 2, 4}, hold > loud ? cOn : 0x3DDC84u, 1);
    c_.text(s.on ? std::to_wstring(std::lround(s.volume * 100)) + L"%" : L"0%", {b.right() - pw, cy - 13, pw, 24}, {13, 600, mixColor(cMute, cInk, t), 2});

    Hit k{{fx - 10, cy - 18, fw + 20, 36}, hid, nullptr, [this, id] { sourceMenu(id); }, nullptr, (LPCWSTR)IDC_HAND, L""};
    k.drag = [this, id, fx, fw](float x, float, int phase) {
        float next = std::clamp((x - fx) / fw, 0.f, 1.f) * 1.5f;
        if (phase < 2) volume(id, next, false);
        else if (Source* s = set_.find(id)) volume(id, s->volume, true);
    };
    k.wheel = [this, id](int steps) { if (Source* s = set_.find(id)) volume(id, (s->on ? s->volume : 0) + steps * .05f, false); };
    hits_.push_back(k);
    (void)index;
}

// The button, how much there is to clip, and how far back it goes.
void Gallery::clipDial(Box b) {
    c_.fill(b, cPanel, 22);
    int state = live_ ? (int)live_->state : -1;
    float kept = live_ ? live_->kept / 1000.f : 0, part = std::clamp(kept / set_.seconds, 0.f, 1.f);
    bool ready = kept > 1 && (state == Live::Recording || state == Live::Hidden);
    float x = b.x + 22, w = b.w - 44;
    if (b.w >= 330) c_.text(L"Clip", {x, b.y + 14, 80, 34}, {15, 700, cInk, 0, false, -.01f});  // narrow: the lengths speak for themselves
    segments<int>(b.right() - 14, b.y + 13, idOf(143), {{15, L"15 s"}, {30, L"30 s"}, {60, L"1 min"}, {120, L"2 min"}}, set_.seconds, [this](int v) { set_.seconds = v; changed(); });

    // What is in memory, as a line that fills up.
    float y = b.y + 76, fill = anim(idOf(140, 1), ready || state == Live::Recording ? part : 0, 6);
    float since = flash_ ? (now100() - flash_) / 1e7f : 9, glow = since < 1.2f ? 1 - since / 1.2f : 0;
    if (glow > 0) moving_ = true;
    c_.fill({x, y, w, 4}, cRaised2, 2);
    if (fill > .005f) c_.fill({x, y, std::max(4.f, w * fill), 4}, cOn, 2);
    std::wstring line = state < 0 ? L"El grabador está cerrado" : state == Live::Paused ? L"En pausa" : state == Live::Hidden ? L"Tapado: guarda lo que se vio" : !ready ? L"Esperando algo para grabar" : std::to_wstring((int)std::min<float>(kept, set_.seconds)) + L" s listos para clipear";
    c_.text(line, {x, y + 10, w, 22}, {13, 400, cMute});

    // Pause on the left, the button filling the rest.
    float by = b.bottom() - 22 - 48;
    bool paused = state == Live::Paused;
    int pid = idOf(141);
    float pt = anim(pid, hot(pid) ? 1 : 0);
    c_.circle(x + 24, by + 24, 24, mixColor(cRaised, cRaised2, pt));
    c_.icon(paused ? IPlay : IPause, x + 15, by + 15, 18, cInk, 2.1f);
    hit({x, by, 48, 48}, pid, [] { if (HWND r = FindWindowW(kRecorderClass, nullptr)) PostMessageW(r, WM_COMMAND, C_PAUSE, 0); });
    tip(paused ? L"Volver a grabar" : L"Pausar la grabación");

    int id = idOf(140);
    Box k{x + 58, by, w - 58, 48};
    float t = anim(id, hot(id) && ready ? 1 : 0), d = anim(id + 3000000, pressed_ == id && hot(id) ? 1 : 0, 30), on = anim(idOf(140, 2), ready ? 1 : 0, 8);
    Box kk = k.in(k.w * .012f * d, 1.5f * d);
    c_.fill(kk, mixColor(mixColor(cRaised, cOn, on), 0xD4D4D4, t), 24);
    if (glow > 0) c_.frame(kk.in(-3 - 4 * (1 - glow)), cOn, 27 + 4 * (1 - glow), 1.5f, glow);
    uint32_t ink = on > .5f ? cBg : cDim;
    std::wstring label = glow > 0 ? L"Guardado" : L"Clipear", key = keyName(set_.key, set_.mods);
    Style ls{15, 700, ink, 0, false, -.01f}, ks{12.5f, 600, on > .5f ? 0x6E6E6Eu : 0x4A4A4Au};
    float lw = c_.measure(label, ls), kw = c_.measure(key, ks) + 16, total = lw + 10 + kw, lx = k.x + (k.w - total) / 2;
    if (glow > 0) c_.icon(ICheck, lx - 24, k.y + 15, 18, ink, 2.4f);
    c_.text(label, {lx, k.y, lw + 4, 47}, ls);
    Box kb{lx + lw + 10, k.y + 13, kw, 22};
    c_.frame(kb, ks.color, 11, 1.3f);
    c_.text(key, {kb.x, kb.y, kb.w, 21}, {12.5f, 600, ks.color, 1});
    hits_.push_back({k, id, [this, ready]() {
        HWND rec = FindWindowW(kRecorderClass, nullptr);
        if (!ready || !rec) toast(L"Todavía no hay nada grabado para clipear");
        else PostMessageW(rec, WM_COMMAND, C_CLIP, 0);
    }, nullptr, nullptr, (LPCWSTR)IDC_HAND, L""});
    tip(L"Guarda los últimos " + std::to_wstring(set_.seconds) + L" s. En el juego: " + key);
}

}  // namespace ui
