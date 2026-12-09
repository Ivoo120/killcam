#include "ui.h"

namespace ui {

Gallery* gSelf = nullptr;

// ------------------------------------------------------------ what only the window remembers

static std::wstring prefsPath() { return dataFolder() + L"\\ventana.ini"; }

void Prefs::load() {
    std::wstring f = prefsPath();
    auto num = [&](const wchar_t* k, int d) { return (int)GetPrivateProfileIntW(L"Ventana", k, d, f.c_str()); };
    welcomed = num(L"bienvenida", 0);
    sort = std::clamp(num(L"orden", 0), 0, 3);
    filter = std::clamp(num(L"filtro", 0), 0, 2);
    autoUpdate = num(L"actualizar", 1);
    wchar_t t[64];
    GetPrivateProfileStringW(L"Ventana", L"ultima_busqueda", L"0", t, 64, f.c_str());
    checked = wcstoull(t, nullptr, 10);
    favorites.clear();
    std::vector<wchar_t> buf(1 << 18);
    DWORD n = GetPrivateProfileSectionW(L"Favoritos", buf.data(), (DWORD)buf.size(), f.c_str());
    for (const wchar_t* p = buf.data(); p < buf.data() + n && *p; p += wcslen(p) + 1)
        if (const wchar_t* eq = wcschr(p, L'=')) favorites.insert(eq + 1);
}

void Prefs::save() const {
    std::wstring f = prefsPath();
    if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) {  // so names in any alphabet survive
        HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        DWORD n;
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, "\xFF\xFE", 2, &n, nullptr);
            CloseHandle(h);
        }
    }
    auto put = [&](const wchar_t* k, const std::wstring& v) { WritePrivateProfileStringW(L"Ventana", k, v.c_str(), f.c_str()); };
    put(L"bienvenida", welcomed ? L"1" : L"0");
    put(L"orden", std::to_wstring(sort));
    put(L"filtro", std::to_wstring(filter));
    put(L"actualizar", autoUpdate ? L"1" : L"0");
    put(L"ultima_busqueda", std::to_wstring(checked));
    std::wstring all;
    int n = 1;
    for (auto& p : favorites) all += std::to_wstring(n++) + L"=" + p + L'\0';
    all += L'\0';
    WritePrivateProfileSectionW(L"Favoritos", all.c_str(), f.c_str());
}

// ------------------------------------------------------------ small pieces

float Gallery::anim(int id, float target, float speed) {
    auto [it, fresh] = anim_.try_emplace(id, target);
    float& v = it->second;
    if (!fresh && v != target) {
        v += (target - v) * std::min(1.f, dt_ * speed);
        if (std::abs(v - target) < .004f * std::max(1.f, std::abs(target))) v = target;
        else moving_ = true;
    }
    return v;
}

void Gallery::hit(const Box& b, int id, std::function<void()> click, LPCWSTR cursor) { hits_.push_back({b, id, std::move(click), nullptr, nullptr, cursor, L""}); }

uint32_t mixColor(uint32_t a, uint32_t b, float t) {
    uint32_t o = 0;
    for (int s : {16, 8, 0}) o |= (uint32_t)std::lround((a >> s & 255) + ((int)(b >> s & 255) - (int)(a >> s & 255)) * t) << s;
    return o;
}

float Gallery::button(float x, float y, const std::wstring& label, int icon, int id, std::function<void()> click, bool main, float minW, float h) {
    Style st{13.5f, main ? 600 : 500, main ? cBg : cInk, 1};
    float tw = c_.measure(label, st), iw = icon >= 0 ? 16 : 0, gap = iw ? 8 : 0, w = std::max(minW, tw + iw + gap + 34);
    float t = anim(id, hot(id) ? 1 : 0), d = anim(id + 3000000, pressed_ == id && hot(id) ? 1 : 0, 30);
    Box b = Box{x, y, w, h}.in(w * .015f * d, h * .04f * d);
    c_.fill(b, main ? mixColor(cOn, 0xD4D4D4, t) : mixColor(cRaised, cRaised2, t), b.h / 2);
    float cx = x + (w - tw - iw - gap) / 2;
    if (icon >= 0) c_.icon((Icon)icon, cx, y + (h - 16) / 2, 16, st.color, 2.1f);
    c_.text(label, {cx + iw + gap - 4, y, tw + 8, h - 1}, st);
    hit({x, y, w, h}, id, std::move(click));
    return w;
}

float Gallery::round(float cx, float cy, float r, Icon icon, int id, std::function<void()> click, bool main) {
    float t = anim(id, hot(id) ? 1 : 0), d = anim(id + 3000000, pressed_ == id && hot(id) ? 1 : 0, 30), k = r * (1 - .06f * d), s = std::round(r * .95f);
    c_.circle(cx, cy, k, main ? mixColor(cOn, 0xD4D4D4, t) : mixColor(cRaised, cRaised2, t));
    c_.icon(icon, cx - s / 2, cy - s / 2, s, main ? cBg : cInk, 2.1f);
    hit({cx - r, cy - r, r * 2, r * 2}, id, std::move(click));
    return r * 2;
}

float Gallery::iconButton(float x, float y, Icon icon, int id, std::function<void()> click, bool danger) {
    float t = anim(id, hot(id) ? 1 : 0);
    if (t > 0) c_.circle(x + 18, y + 18, 18, cRaised2, t);
    c_.icon(icon, x + 9, y + 9, 18, mixColor(cMute, danger ? cBad : cInk, t), 2);
    hit({x, y, 36, 36}, id, std::move(click));
    return 36;
}

void Gallery::toggle(float x, float y, bool on, int id, std::function<void()> click) {
    float t = anim(id, on ? 1 : 0, 18);
    c_.fill({x, y, 36, 20}, mixColor(cRaised2, cOn, t), 10);
    c_.circle(x + 10 + 16 * t, y + 10, 6.5f, mixColor(cMute, cBg, t));
    if (click) hit({x - 8, y - 12, 52, 44}, id, std::move(click));
}

template <class T> void Gallery::segments(float right, float y, int id, std::vector<std::pair<T, std::wstring>> o, T now, std::function<void(T)> set) {
    std::vector<float> w;
    float total = 6;
    for (auto& [v, n] : o) total += w.emplace_back(c_.measure(n, {13.5f, 500}) + 28);
    float x = right - total, cx = x + 3;
    c_.fill({x, y, total, 36}, cRaised, 18);
    float ax = 0;
    for (size_t i = 0; i < o.size(); i++) {
        if (o[i].first == now) {
            ax = right + anim(id + 100, cx - right, 18);
            c_.fill({ax, y + 3, anim(id + 101, w[i], 18), 30}, cOn, 15);
        }
        cx += w[i];
    }
    cx = x + 3;
    for (size_t i = 0; i < o.size(); i++) {
        // The text turns black as the white piece slides under it.
        float under = std::clamp(1 - std::abs(ax - cx) / std::max(1.f, w[i]), 0.f, 1.f);
        uint32_t idle = hot(id + (int)i) ? cInk : cMute;
        c_.text(o[i].second, {cx, y, w[i], 35}, {13.5f, 500, under > .5f ? cBg : idle, 1});
        T v = o[i].first;
        hit({cx, y, w[i], 36}, id + (int)i, [set, v] { set(v); });
        cx += w[i];
    }
}

void Gallery::place(HWND e, const Box& b, bool show) {
    if (show) {
        float s = c_.scale();
        SetWindowPos(e, nullptr, (int)std::lround(b.x * s), (int)std::lround(b.y * s), (int)std::lround(b.w * s), (int)std::lround(b.h * s), SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW * (IsWindowVisible(e) != 0));
    }
    if ((IsWindowVisible(e) != 0) != show) {
        if (!show && GetFocus() == e) SetFocus(wnd_);
        ShowWindow(e, show ? SW_SHOWNA : SW_HIDE);
    }
}

void Gallery::toast(const std::wstring& s, std::function<void()> undo, const std::wstring& label, const std::wstring& sub) {
    toast_ = s;
    toastSub_ = sub;
    toastLabel_ = label;
    undo_ = std::move(undo);
    toastUntil_ = now100() + (undo_ ? 65 : sub.empty() ? 35 : 60) * kSecond / 10;
    anim_[idOf(90)] = 0;
    dirty();
}

// ------------------------------------------------------------ clips

ItemPtr Gallery::find(const std::wstring& path) {
    for (auto& i : items_) if (i->f.path == path) return i;
    return nullptr;
}

void Gallery::rescan() {
    auto files = scanClips(root_);
    std::map<std::wstring, ItemPtr> old;
    for (auto& i : items_) old[i->f.path] = i;
    items_.clear();
    games_.clear();
    for (auto& f : files) {
        if (std::any_of(removed_.begin(), removed_.end(), [&](const ItemPtr& r) { return r->f.path == f.path; })) continue;
        auto it = old.find(f.path);
        ItemPtr i;
        if (it != old.end() && it->second->f.written == f.written && it->second->f.bytes == f.bytes) i = it->second;
        else {
            i = std::make_shared<Item>();
            i->fresh = set_.lastVisit && f.written > set_.lastVisit;
        }
        i->f = f;
        games_[f.game]++;
        items_.push_back(i);
    }
    if (view_ == Game && !games_.count(game_)) go(All);
    std::erase_if(selected_, [&](const std::wstring& p) { return !find(p); });
    if (clip_) {
        auto same = find(clip_->f.path);
        if (!same && std::find(removed_.begin(), removed_.end(), clip_) == removed_.end()) closeClip();
        else if (same) clip_ = same;
    }
    if (!openWhenSeen_.empty()) {
        auto i = find(openWhenSeen_);
        openWhenSeen_.clear();
        if (i) {
            i->fresh = false;
            openClip(i);
        }
    }
    dirty();
}

static bool blurred(const Item& i) { return (i.ready && i.info.blurred) || i.f.title.find(L"(blur ") != std::wstring::npos; }

// The clips of this page: its game or the favourites, what the search and the filter let through, in the chosen order.
std::vector<ItemPtr> Gallery::shown() {
    std::vector<ItemPtr> o;
    std::wstring q = lower(query_);
    for (auto& i : items_) {
        if (view_ == Game && i->f.game != game_) continue;
        if (view_ == Favs && !isFav(i->f.path)) continue;
        if (!q.empty() && lower(i->f.title + L" " + i->f.game).find(q) == std::wstring::npos) continue;
        if (prefs_.filter && !blurred(*i) && !i->ready && !i->failed) continue;  // not known yet: it shows up when it is
        if (prefs_.filter == 1 && !blurred(*i)) continue;
        if (prefs_.filter == 2 && blurred(*i)) continue;
        o.push_back(i);
    }
    if (prefs_.sort == 1) std::stable_sort(o.begin(), o.end(), [](auto& a, auto& b) { return a->f.stamp < b->f.stamp; });
    if (prefs_.sort == 2) std::stable_sort(o.begin(), o.end(), [](auto& a, auto& b) { return (a->ready ? a->info.duration : -1) > (b->ready ? b->info.duration : -1); });
    if (prefs_.sort == 3) std::stable_sort(o.begin(), o.end(), [](auto& a, auto& b) { return a->f.bytes > b->f.bytes; });
    return o;
}

std::vector<ItemPtr> Gallery::selection() {
    std::vector<ItemPtr> o;
    for (auto& i : shown()) if (selected_.count(i->f.path)) o.push_back(i);
    return o;
}

// Ctrl+click picks one more, Shift+click a run of them; once something is picked, a plain click picks too.
void Gallery::cardClick(ItemPtr i) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    const std::wstring& p = i->f.path;
    if (shift && !anchor_.empty()) {
        auto l = shown();
        auto a = std::find_if(l.begin(), l.end(), [&](auto& x) { return x->f.path == anchor_; });
        auto b = std::find(l.begin(), l.end(), i);
        if (a != l.end() && b != l.end()) {
            if (a > b) std::swap(a, b);
            for (auto k = a; k <= b; ++k) selected_.insert((*k)->f.path);
            dirty();
            return;
        }
    }
    if (ctrl || shift || !selected_.empty()) {
        if (!selected_.erase(p)) selected_.insert(p);
        anchor_ = p;
        dirty();
        return;
    }
    openClip(i);
}

void Gallery::favorite(std::vector<ItemPtr> l) {
    if (l.empty()) return;
    bool all = std::all_of(l.begin(), l.end(), [&](auto& i) { return isFav(i->f.path); });
    for (auto& i : l) {
        if (all) prefs_.favorites.erase(i->f.path);
        else prefs_.favorites.insert(i->f.path);
    }
    prefs_.save();
    if (l.size() > 1 || view_ == Clip) toast(all ? (l.size() > 1 ? L"Sacaste " + std::to_wstring(l.size()) + L" clips de favoritos" : L"Ya no es favorito") : (l.size() > 1 ? std::to_wstring(l.size()) + L" clips en favoritos" : L"Agregado a favoritos"));
    if (view_ == Favs && !std::any_of(items_.begin(), items_.end(), [&](auto& i) { return isFav(i->f.path); })) go(All);
    dirty();
}

void Gallery::go(View v, const std::wstring& game) {
    closeClip();
    if (binding_) key(VK_ESCAPE, false);
    if (v != All && v != Game && v != Favs && v != Clip) selected_.clear();
    if (v != view_ || game != game_) selected_.clear();
    view_ = v;
    game_ = game;
    scroll_ = scrollTo_ = 0;
    entered_ = now100();
    if (v == Config || v == Studio) {
        set_.load();
        boot_ = startsWithWindows();
    }
    chosen_ = 0;
    if (v == Blur) refreshJobs(), wantPreview();
    if (v == Studio) if (HWND r = FindWindowW(kRecorderClass, nullptr)) look(), PostMessageW(r, RM_LOOK, 0, 0);
    dirty();
}

void Gallery::openClip(ItemPtr i) {
    if (view_ != Clip) {
        backView_ = view_;
        backScroll_ = scroll_;
    }
    if (preview_) player_.close();
    preview_ = false;
    over_.reset();
    player_.close();
    c_.dropVideo();
    work_.dropStrips();
    i->fresh = false;
    if (!i->ready) {
        i->info = readInfo(i->f.path);
        i->ready = i->info.ok;
    }
    if (!i->info.ok) {
        toast(L"No pude abrir ese archivo");
        return;
    }
    clip_ = i;
    view_ = Clip;
    a_ = 0;
    b_ = i->info.duration;
    strip_.clear();
    stripSerial_++;
    SetWindowTextW(name_, i->f.title.c_str());
    player_.open(i->f.path, i->info, true);
    player_.seek(0);
    player_.play(true);
    entered_ = now100();
    toastUntil_ = undo_ ? toastUntil_ : 0;
    SetFocus(wnd_);
    dirty();
}

void Gallery::closeClip() {
    if (view_ != Clip) return;
    player_.close();
    c_.dropVideo();
    work_.dropStrips();
    clip_.reset();
    view_ = backView_;
    scroll_ = scrollTo_ = backScroll_;
    entered_ = now100();
    dirty();
}

// Deleting first only hides the clips. The files leave the PC when the message is gone, so undo costs nothing.
void Gallery::flushRemoved() {
    if (removed_.empty()) return;
    bool favs = false;
    for (auto& i : removed_) {
        deleteForGood(i->f.path);
        favs = prefs_.favorites.erase(i->f.path) || favs;
    }
    if (favs) prefs_.save();
    removed_.clear();
}

void Gallery::removeClip(ItemPtr i) { removeClips({i}); }

void Gallery::removeClips(std::vector<ItemPtr> l) {
    if (l.empty()) return;
    flushRemoved();
    for (auto& i : l) {
        if (clip_ == i) closeClip();
        if (over_ == i && preview_) {
            player_.close();
            preview_ = false;
            over_.reset();
        }
        selected_.erase(i->f.path);
    }
    removed_ = l;
    rescan();
    std::wstring what = l.size() == 1 ? L"“" + l[0]->f.title + L"”" : std::to_wstring(l.size()) + L" clips";
    toast(L"Borraste " + what + L" de tu PC", [this] {
        removed_.clear();
        toastUntil_ = 0;
        rescan();
    });
}

void Gallery::renameClip(const std::wstring& to) {
    if (!clip_) return;
    std::wstring t = to;
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    while (!t.empty() && iswspace(t.front())) t.erase(t.begin());
    if (t.empty() || t == clip_->f.title) {
        SetWindowTextW(name_, clip_->f.title.c_str());
        return;
    }
    std::wstring dir = clip_->f.path.substr(0, clip_->f.path.find_last_of(L'\\') + 1), next = freePath(dir + safeFileName(t) + L".mp4");
    // Windows will not rename an open file: let go of it for a moment.
    double at = player_.position();
    bool was = player_.playing();
    std::vector<bool> mix;
    for (size_t k = 0; k < clip_->info.audio.size(); k++) mix.push_back(player_.trackOn((int)k));
    player_.close();
    bool ok = MoveFileExW(clip_->f.path.c_str(), next.c_str(), 0);
    if (ok) {
        // The name carried the date; keep it in the file so the clip stays in its place.
        FILETIME local, utc;
        SYSTEMTIME u;
        HANDLE h = CreateFileW(next.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            if (TzSpecificLocalTimeToSystemTime(nullptr, &clip_->f.when, &u) && SystemTimeToFileTime(&u, &utc)) {
                SetFileTime(h, nullptr, nullptr, &utc);
                clip_->f.written = (uint64_t)utc.dwHighDateTime << 32 | utc.dwLowDateTime;
            }
            CloseHandle(h);
        }
        (void)local;
        if (prefs_.favorites.erase(clip_->f.path)) {
            prefs_.favorites.insert(next);
            prefs_.save();
        }
        selected_.erase(clip_->f.path);
        clip_->f.path = next;
        clip_->f.title = next.substr(dir.size(), next.size() - dir.size() - 4);
    } else toast(L"No pude cambiar el nombre. ¿El clip está abierto en otro programa?");
    SetWindowTextW(name_, clip_->f.title.c_str());
    player_.open(clip_->f.path, clip_->info, true);
    for (size_t k = 0; k < mix.size(); k++) player_.setTrack((int)k, mix[k]);
    player_.seek(at);
    player_.play(was);
    dirty();
}

void Gallery::saveCut(bool replace) {
    if (!clip_ || busy_) return;
    busy_ = true;
    Work w{Work::Cut};
    w.path = clip_->f.path;
    w.a = a_;
    w.b = b_;
    w.replace = replace;
    w.out = replace ? w.path : freePath(w.path.substr(0, w.path.size() - 4) + L" (recorte).mp4");
    if (replace) player_.close();
    work_.add(std::move(w));
    dirty();
}

void Gallery::finished(Done* p) {
    std::unique_ptr<Done> d(p);
    if (d->w.kind == Work::Thumb) {
        work_.landed(d->w.path);
        if (auto i = find(d->w.path); i && i->f.written == d->w.written) {
            i->ready = d->info.ok;
            i->failed = !d->info.ok;
            i->info = d->info;
            i->thumb = c_.bitmap(d->pic);
            if (d->info.ok && !i->thumb) i->failed = true;
        }
    } else if (d->w.kind == Work::Strip) {
        if (d->w.serial == stripSerial_ && d->w.index < (int)strip_.size()) strip_[d->w.index] = c_.bitmap(d->pic);
    } else {
        busy_ = false;
        if (d->error.empty()) {
            std::wstring was = d->w.path;
            if (clip_ && clip_->f.path == was) openWhenSeen_ = d->w.out;
            if (d->w.replace && clip_) clip_->f.written = 0;
            rescan();
            toast(d->w.replace ? L"Clip recortado. El original quedó en la papelera." : L"Recorte guardado. El original sigue en la galería.");
        } else {
            toast(L"No pude guardar el recorte: " + widen(d->error));
            if (d->w.replace && clip_ && GetFileAttributesW(clip_->f.path.c_str()) != INVALID_FILE_ATTRIBUTES) openClip(clip_);
        }
    }
    dirty();
}

void Gallery::copy(ItemPtr i) { toast(copyFileToClipboard(wnd_, i->f.path) ? L"Clip copiado. Pegalo en Discord con Ctrl + V." : L"No pude copiar el clip"); }

void Gallery::clipMenu(ItemPtr i) {
    if (!selected_.empty() && selected_.count(i->f.path)) {  // the menu of a picked clip works on all of them
        auto l = selection();
        popup({{L"Favorito", IStar, [this, l] { favorite(l); }},
               {L"Blurear", IBlur, [this, l] { for (auto& x : l) enqueueBlur(x, true); toast(L"A la cola del blur"); }},
               {L""},
               {L"Borrar " + std::to_wstring(l.size()) + L" de la PC", ITrash, [this, l] { removeClips(l); }, true}});
        return;
    }
    popup({{L"Abrir", IPlay, [this, i] { openClip(i); }},
           {isFav(i->f.path) ? L"Sacar de favoritos" : L"Favorito", IStar, [this, i] { favorite({i}); }},
           {L"Seleccionar", ICheck, [this, i] { selected_.insert(i->f.path); anchor_ = i->f.path; dirty(); }},
           {L"Copiar", ICopy, [this, i] { copy(i); }},
           {L"Blurear", IBlur, [this, i] { openBlur(i); }},
           {L"Ver en la carpeta", IFolder, [i] { showInFolder(i->f.path); }},
           {L""},
           {L"Borrar de la PC", ITrash, [this, i] { removeClip(i); }, true}});
}

// ------------------------------------------------------------ settings

void Gallery::changed(bool) {
    set_.save();
    if (HWND r = FindWindowW(kRecorderClass, nullptr)) {
        DWORD_PTR answer = 0;
        SendMessageTimeoutW(r, RM_RELOAD, 0, 0, SMTO_ABORTIFHUNG, 3000, &answer);
        keyBad_ = answer == 2;
    }
    dirty();
}

// ------------------------------------------------------------ drawing
// Everything that can be touched is a circle or ends in one.

void Gallery::navigation(float cx) {
    struct Tab { const wchar_t* name; View view; };
    static const Tab tabs[] = {{L"Estudio", Studio}, {L"Clips", All}, {L"Blur", Blur}, {L"Configuración", Config}};
    auto here = [&](View v) { return v == view_ || (v == All && (view_ == Game || view_ == Clip || view_ == Favs)); };
    float total = 8, w[4];
    for (int i = 0; i < 4; i++) total += w[i] = c_.measure(tabs[i].name, {14, 500}) + 34;
    float x = std::round(cx - total / 2) + 4, y = (kBar - 40) / 2;
    c_.fill({x - 4, y, total, 40}, cPanel, 20);
    float at = x, px = 0, pw = 0;
    for (int i = 0; i < 4; i++) {
        if (here(tabs[i].view)) {
            px = cx + anim(idOf(1, 50), at - cx, 13);
            pw = anim(idOf(1, 51), w[i], 13);
            c_.fill({px, y + 4, pw, 32}, cRaised2, 16);
        }
        at += w[i];
    }
    for (int i = 0; i < 4; i++) {
        int id = idOf(1, i);
        float mid = x + w[i] / 2;
        bool lit = mid > px && mid < px + pw;  // the white piece is under the word right now
        c_.text(tabs[i].name, {x, y, w[i], 39}, {14, 500, lit ? cInk : mixColor(cMute, cInk, anim(id, hot(id) ? 1 : 0)), 1});
        View to = tabs[i].view;
        hit({x, y, w[i], 40}, id, [this, to] { if (to != view_) go(to); });
        tip(std::wstring(tabs[i].name) + L"  Ctrl+" + std::to_wstring(i + 1));
        x += w[i];
    }
}

void Gallery::topbar(Box b, float in) {
    c_.move(0, (in - 1) * b.h);
    c_.fade(in);
    c_.fill(b, cBg);
    c_.mark(20, 18, 24);
    c_.text(L"killcam", {54, 0, 130, kBar - 1}, {18, 700, cInk, 0, false, -.02f});
    navigation(b.w / 2);

    if (update_->state == UpdateState::Available || update_->state == UpdateState::Installing) {  // a new version, until it is installed
        bool going = update_->state == UpdateState::Installing;
        std::wstring s = going ? L"Actualizando " + std::to_wstring((int)(update_->progress * 100)) + L"%" : L"Versión nueva";
        float pw = c_.measure(s, {13, 600}) + 50;
        button(b.w - 150 - pw, (kBar - 32) / 2, s, IDownload, idOf(4), [this] { if (update_->state == UpdateState::Available) startUpdate(); }, !going, 0, 32);
        tip(going ? L"Cuando termine se abre sola" : L"Actualizar a la " + update_->release.version);
        if (going) moving_ = true;
    }
    for (int i = 0; i < 3; i++) {  // minimise, maximise, close
        float cx = b.w - 120 + 42.f * i, cy = kBar / 2, t = anim(idOf(3, i), frameHot_ == i + 1 ? 1 : 0, 20);
        if (t > 0) c_.circle(cx, cy, 17, i == 2 ? cOn : cRaised2, t);
        uint32_t ink = mixColor(cMute, i == 2 ? cBg : cInk, t);
        if (i == 0) c_.line(cx - 5, cy, cx + 5, cy, ink, 1.3f);
        else if (i == 2) {
            c_.line(cx - 4.5f, cy - 4.5f, cx + 4.5f, cy + 4.5f, ink, 1.4f);
            c_.line(cx + 4.5f, cy - 4.5f, cx - 4.5f, cy + 4.5f, ink, 1.4f);
        } else if (IsZoomed(wnd_)) {
            c_.frame({cx - 5.5f, cy - 2.5f, 8, 8}, ink, 2.5f, 1.3f);
            c_.arc(cx + 2.5f, cy - 2.5f, 3, 0, .25f, ink, 1.3f);
            c_.line(cx - 1.5f, cy - 5.5f, cx + 2.5f, cy - 5.5f, ink, 1.3f);
            c_.line(cx + 5.5f, cy - 2.5f, cx + 5.5f, cy + 1.5f, ink, 1.3f);
        } else c_.frame({cx - 5, cy - 5, 10, 10}, ink, 3, 1.3f);
    }
    c_.fade(1);
    c_.move(0, 0);
}

// Things arrive one after the other, from below.
float Gallery::arrive(int order) {
    float t = std::clamp((now100() - entered_ - order * 260000.f) / 4.6e6f, 0.f, 1.f), e = 1 - std::pow(1 - t, 4.f);
    if (t < 1) moving_ = true;
    c_.fade(e);
    c_.move(0, (1 - e) * 12);
    return e;
}
void Gallery::settle() {
    c_.fade(1);
    c_.move(0, 0);
}

void Gallery::list(Box b) {
    const float side = std::max(28.f, (b.w - 1560) / 2), gap = 20;
    Box in{b.x + side, b.y, b.w - side * 2, b.h};
    auto l = shown();
    uint64_t total = 0;
    size_t count = 0, favs = 0;
    for (auto& i : items_) {
        favs += isFav(i->f.path);
        if ((view_ == Game && i->f.game != game_) || (view_ == Favs && !isFav(i->f.path))) continue;
        total += i->f.bytes;
        count++;
    }
    arrive(0);
    c_.text(view_ == Game ? game_ : view_ == Favs ? L"Favoritos" : L"Clips", {in.x, in.y + 10, in.w - 460, 36}, {28, 700, cInk, 0, false, -.02f});
    // While searching or filtering, how many of them are on screen.
    std::wstring n = l.size() != count ? std::to_wstring(l.size()) + L" de " + std::to_wstring(count) : std::to_wstring(count);
    c_.text(n + (count == 1 ? L" clip, " : L" clips, ") + sizeText(total) + L" en tu PC", {in.x, in.y + 46, in.w - 460, 20}, {13, 400, cMute});
    float fw = c_.measure(L"Abrir carpeta", {13.5f, 500}) + 34;
    button(in.right() - fw, in.y + 18, L"Abrir carpeta", -1, idOf(5), [this] {
        std::wstring d = view_ == Game && game_ != L"Otros" ? root_ + L"\\" + game_ : root_;
        ShellExecuteW(nullptr, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }, false, 0, 40);
    Box s{in.right() - fw - 10 - 270, in.y + 18, 270, 40};
    c_.fill(s, cPanel, 20);
    if (float f = anim(idOf(6), GetFocus() == search_ ? 1 : 0); f > 0) c_.frame(s, cOn, 20, 1.5f, f);
    c_.icon(ISearch, s.x + 15, s.y + 12, 16, cMute, 2.2f);
    // The field is a plain Windows one; while it is empty and idle, its words are drawn here instead.
    bool typing = GetFocus() == search_ || !query_.empty();
    if (!typing) c_.text(L"Buscar un clip", {s.x + 40, s.y, s.w - 60, 39}, {14, 400, cDim});
    place(search_, {s.x + 40, s.y + 9, s.w - 60, 23}, intro_ < 0 && !modal() && typing);
    hit(s, idOf(7), [this] { ShowWindow(search_, SW_SHOWNA); SetFocus(search_); }, (LPCWSTR)IDC_IBEAM);
    tip(L"Buscar  Ctrl+F");

    // Order and filter, at the right of the first row of pills.
    static const wchar_t* sortNames[] = {L"Más nuevos", L"Más viejos", L"Más largos", L"Más pesados"};
    static const wchar_t* filterNames[] = {L"Con y sin blur", L"Blureados", L"Sin blur"};
    float y = in.y + 82, firstY = y;
    float sw = c_.measure(sortNames[prefs_.sort], {13.5f, 500}) + 58, fw2 = c_.measure(filterNames[prefs_.filter], {13.5f, 500}) + 58;
    float sx = in.right() - sw, fx = sx - 8 - fw2;
    button(sx, y, sortNames[prefs_.sort], ISort, idOf(8), [this, sx, y] { sortMenu(sx, y + 38); }, false, 0, 32);
    tip(L"Ordenar los clips");
    button(fx, y, filterNames[prefs_.filter], IBlur, idOf(9), [this, fx, y] { filterMenu(fx, y + 38); }, false, 0, 32);
    tip(L"Mostrar solo los blureados o los que no");

    // One pill per game, and one for the favourites.
    float x = in.x;
    auto pill = [&](int id, const std::wstring& name, size_t k, bool on, std::function<void()> click, bool star = false) {
        std::wstring ks = std::to_wstring(k);
        float nw = c_.measure(name, {13, 500}), kw = c_.measure(ks, {12}), lead = star ? 20 : 0, w = nw + kw + 33 + lead;
        float limit = y == firstY ? fx - 12 : in.right();
        if (x + w > limit && x > in.x) x = in.x, y += 38;
        Box p{x, y, w, 32};
        float t = anim(id, on ? 1 : 0);
        c_.fill(p, mixColor(hot(id) ? cRaised2 : cPanel, cOn, t), 16);
        if (star) c_.icon(IStar, x + 12, y + 8, 16, t > .5f ? cBg : cInk, 1.8f, true);
        c_.text(name, {x + 14 + lead, y, nw + 2, 31}, {13, 500, t > .5f ? cBg : cInk});
        c_.text(ks, {x + 20 + nw + lead, y, kw + 2, 31}, {12, 400, t > .5f ? 0x6A6A6A : cMute});
        hit(p, id, std::move(click));
        x += w + 8;
    };
    pill(idOf(2), L"Todos", items_.size(), view_ == All, [this] { go(All); });
    if (favs) pill(idOf(2, 9000), L"Favoritos", favs, view_ == Favs, [this] { go(Favs); }, true);
    int gi = 1;
    for (auto& [g, k] : games_) {
        std::wstring name = g;
        pill(idOf(2, gi++), g, k, view_ == Game && game_ == g, [this, name] { go(Game, name); });
    }
    settle();
    float top = y + 46;
    Box area{b.x, top, b.w, b.bottom() - top};
    std::vector<Work> want;
    // Sorting by length or filtering by blur needs to know every clip, not only the ones on screen.
    auto everything = [&] {
        if (prefs_.sort == 2 || prefs_.filter)
            for (auto& i : items_) if (!i->ready && !i->failed) want.push_back({Work::Thumb, i->f.path, L"", 0, 0, 0, 0, 0, false, i->f.written});
    };
    if (l.empty()) {
        float ey = area.y + area.h * .3f;
        bool none = items_.empty(), searching = !query_.empty();
        arrive(2);
        c_.text(none ? L"Todavía no hay clips" : searching ? L"No hay clips con ese nombre" : L"No hay clips acá", {area.x, ey, area.w, 26}, {18, 600, cInk, 1, false, -.02f, true});
        c_.text(none ? L"Abrí un juego y tocá " + keyName(set_.key, set_.mods) + L" cuando pase algo bueno." : searching ? L"Probá con otra palabra o con el nombre del juego." : L"Probá con otro filtro arriba a la derecha.", {area.x, ey + 28, area.w, 22}, {14, 400, cMute, 1});
        settle();
        everything();
        work_.want(std::move(want));
        scrollMax_ = 0;
        return;
    }
    int cols = std::max(1, (int)((in.w + gap) / (240 + gap)));
    float cw = (in.w - gap * (cols - 1)) / cols, iw = cw, ih = iw * 9 / 16, ch = ih + 84;
    c_.clip(area);
    y = area.y + 4 - scroll_;
    std::wstring day;
    int col = 0, order = 2;
    bool first = true, byDay = prefs_.sort < 2;
    ItemPtr under;
    float rowTop = 0;
    for (auto& i : l) {
        std::wstring d = byDay ? dayName(i->f.when) : L"";
        if (d != day) {
            if (col) y += ch + gap;
            if (!first) y += 12;
            first = false;
            day = d;
            col = 0;
            if (y + 34 > area.y && y < area.bottom()) {
                arrive(order);
                c_.text(d, {in.x, y, 400, 26}, {15, 600});
                settle();
            }
            y += 34;
        }
        Box card{in.x + col * (cw + gap), y, cw, ch};
        if (card.bottom() > area.y && card.y < area.bottom()) {
            if (rowTop != y) rowTop = y, order++;
            int id = idOf(10, (int)(std::hash<std::wstring>{}(i->f.path) % 9000)), trash = id + 6000000, pick = id + 7000000, star = id + 8000000;
            bool on = hot(id) || hot(trash) || hot(pick) || hot(star), sel = selected_.count(i->f.path) > 0, fav = isFav(i->f.path);
            float t = anim(id, on ? 1 : 0), e = arrive(order + col);
            c_.move(0, (1 - e) * 12);
            i->drawn = frame_;
            Box pic{card.x, card.y, iw, ih};
            const float R = 16;
            c_.fill(pic, cPanel, R);
            if (i->thumb) c_.image(i->thumb.Get(), pic, R, anim(id + 1000000, 1, 10));
            else anim_[id + 1000000] = 0;
            if (preview_ && over_ == i && c_.hasVideo()) c_.video(pic, R);
            if (const BlurJob* j = jobFor(i->f.path)) working(pic, *j, std::clamp(pic.h * .3f, 34.f, 56.f), id + 5000000);
            float st = anim(id + 9000000, sel ? 1 : 0, 20);
            if (st > 0) c_.frame(pic.in(-4), cOn, R + 4, 3, st);
            else if (t > 0) c_.frame(pic.in(-4), cOn, R + 4, 2, t);
            if (!i->thumb && !i->failed) want.push_back({Work::Thumb, i->f.path, L"", 0, 0, 0, 0, 0, false, i->f.written});
            if (i->failed) c_.text(L"No se puede mostrar", pic, {12.5f, 400, cDim, 1});
            auto badge = [&](const std::wstring& s, float bx, float by, bool right, bool bright) {
                float w = c_.measure(s, {12, bright ? 600 : 500}) + 18;
                Box k{right ? bx - w : bx, by, w, 24};
                c_.fill(k, bright ? cOn : cBg, 12, bright ? 1 : .78f);
                c_.text(s, {k.x, k.y, k.w, 23}, {12, bright ? 600 : 500, bright ? cBg : cInk, 1});
            };
            if (i->ready) {
                badge(lengthText(i->info.duration), pic.right() - 9, pic.bottom() - 33, true, false);
                if (i->info.fps > 90) badge(std::to_wstring((int)std::lround(i->info.fps)) + L" fps", pic.x + 9, pic.bottom() - 33, false, false);
            }
            if (i->fresh) badge(L"Nuevo", pic.x + 9, pic.y + 9, false, true);
            c_.text(i->f.title, {card.x + 6, pic.bottom() + 8, cw - 12, 20}, {14.5f, 600});
            wchar_t hm[16];
            swprintf(hm, 16, L"%d:%02d", i->f.when.wHour, i->f.when.wMinute);
            c_.text(view_ != Game ? i->f.game + L", " + hm : std::wstring(hm), {card.x + 6, pic.bottom() + 28, cw - 12, 18}, {12.5f, 400, cMute});
            // Under each clip: whether it went through the blur. The mark lives in the file, so a new name keeps it.
            bool bl = blurred(*i);
            std::wstring tag = bl ? L"Blureado" : L"Sin blur";
            float tw = c_.measure(tag, {12, 600}) + 22 + (bl ? 16 : 0);
            Box k{card.x + 6, pic.bottom() + 54, tw, 24};
            c_.fill(k, bl ? cOn : cRaised, 12);
            if (bl) c_.icon(IBlur, k.x + 9, k.y + 5, 14, cBg, 2.2f);
            c_.text(tag, {k.x + (bl ? 16 : 0), k.y, k.w - (bl ? 16 : 0), 23}, {12, 600, bl ? cBg : cMute, 1});
            settle();
            Box seen = card;
            if (seen.y < area.y) seen.h -= area.y - seen.y, seen.y = area.y;
            seen.h = std::min(seen.h, area.bottom() - seen.y);
            hits_.push_back({seen, id, [this, i] { cardClick(i); }, [this, i] { clipMenu(i); }, nullptr, (LPCWSTR)IDC_HAND, i->f.path});
            // Pushed after the card, so they win the click. They arrive with it.
            arrive(order + col);
            if (pic.y + 8 >= area.y && (on || sel || !selected_.empty())) {  // the round box to pick it
                float cx = pic.right() - 20, cy = pic.y + 20, h = anim(pick, hot(pick) ? 1 : 0);
                c_.circle(cx, cy, 12 + h, sel ? cOn : cBg, sel ? 1 : .55f);
                if (sel) c_.icon(ICheck, cx - 8, cy - 8, 16, cBg, 2.6f);
                else c_.arc(cx, cy, 11 + h, 0, 1, cOn, 1.8f);
                hit({cx - 16, cy - 16, 32, 32}, pick, [this, p = i->f.path] { if (!selected_.erase(p)) selected_.insert(p); anchor_ = p; dirty(); });
                tip(sel ? L"Quitar de la selección" : L"Seleccionar  Ctrl+clic");
            }
            if (pic.bottom() + 48 >= area.y && pic.bottom() + 84 <= area.bottom()) {
                float bx = card.right() - 38 - 34, by = pic.bottom() + 48, h = anim(star, hot(star) ? 1 : 0);
                if (h > 0) c_.circle(bx + 18, by + 18, 18, cRaised2, h);
                c_.icon(IStar, bx + 9, by + 9, 18, fav ? cInk : mixColor(cMute, cInk, h), 1.9f, fav);
                hit({bx, by, 36, 36}, star, [this, i] { favorite({i}); });
                tip(fav ? L"Sacar de favoritos  F" : L"Favorito  F");
                iconButton(card.right() - 38, by, ITrash, trash, [this, i] { removeClip(i); }, true);
                tip(L"Borrar de la PC  Supr");
            }
            settle();
            if (on) under = i;
        }
        if (++col == cols) {
            col = 0;
            y += ch + gap;
        }
    }
    if (col) y += ch + gap;
    c_.unclip();
    scrollMax_ = std::max(0.f, y + scroll_ - area.y - area.h + 14 + (selected_.empty() ? 0 : 70));
    scrollbar(area);
    everything();
    work_.want(std::move(want));

    // A clip starts moving when the mouse rests on it.
    if (under != over_) {
        if (preview_) player_.close();
        preview_ = false;
        c_.dropVideo();
        over_ = under;
        overSince_ = now100();
    }
    if (over_ && over_->ready && !preview_ && !drag_ && intro_ < 0 && !modal()) {
        if (now100() - overSince_ > kSecond * 35 / 100) {
            preview_ = true;
            vidW_ = iw;
            vidH_ = ih;
            player_.open(over_->f.path, over_->info, false);
            player_.seek(std::max(0.0, over_->info.duration - 8));
            player_.play(true);
        }
        moving_ = true;
    }
}

void Gallery::sortMenu(float x, float y) {
    static const wchar_t* names[] = {L"Más nuevos primero", L"Más viejos primero", L"Más largos primero", L"Más pesados primero"};
    std::vector<MenuItem> m;
    for (int k = 0; k < 4; k++) m.push_back({names[k], prefs_.sort == k ? ICheck : -1, [this, k] { prefs_.sort = k; prefs_.save(); scroll_ = scrollTo_ = 0; dirty(); }});
    popup(m, x, y);
}

void Gallery::filterMenu(float x, float y) {
    static const wchar_t* names[] = {L"Con y sin blur", L"Solo los blureados", L"Solo los que no tienen blur"};
    std::vector<MenuItem> m;
    for (int k = 0; k < 3; k++) m.push_back({names[k], prefs_.filter == k ? ICheck : -1, [this, k] { prefs_.filter = k; prefs_.save(); scroll_ = scrollTo_ = 0; dirty(); }});
    popup(m, x, y);
}

// At the bottom while clips are picked: what can be done with all of them at once.
void Gallery::selectionBar(Box all) {
    auto l = selection();
    float e = anim(idOf(95), l.empty() ? 0 : 1, 16);
    if (e <= 0 || l.empty()) return;
    std::wstring what = std::to_wstring(l.size()) + (l.size() == 1 ? L" seleccionado" : L" seleccionados");
    bool allFav = std::all_of(l.begin(), l.end(), [&](auto& i) { return isFav(i->f.path); });
    struct B { const wchar_t* label; Icon icon; std::function<void()> act; std::wstring tipText; bool danger; };
    std::vector<B> bs = {
        {allFav ? L"Sacar de favoritos" : L"Favorito", IStar, [this, l] { favorite(l); }, L"F", false},
        {L"Copiar", ICopy, [this, l] {
            std::vector<std::wstring> p;
            for (auto& i : l) p.push_back(i->f.path);
            toast(copyFilesToClipboard(wnd_, p) ? L"Copiados. Pegalos en Discord o en una carpeta con Ctrl + V." : L"No pude copiarlos");
        }, L"Ctrl+C", false},
        {L"Blurear", IBlur, [this, l] {
            for (auto& i : l) enqueueBlur(i, true);
            toast(std::to_wstring(l.size()) + (l.size() == 1 ? L" clip a la cola del blur" : L" clips a la cola del blur"), nullptr, L"", L"Se hacen de a uno, con los ajustes de la pestaña Blur. Cada uno reemplaza a su original.");
        }, L"B", false},
        {L"Borrar", ITrash, [this, l] { removeClips(l); }, L"Supr", true},
    };
    float w = 24 + c_.measure(what, {14, 600}) + 20;
    for (auto& b : bs) w += c_.measure(b.label, {13.5f, 500}) + 58 + 8;
    w += 44;
    Box bar{std::round((all.w - w) / 2), all.h - 76 + (1 - e) * 16, w, 56};
    c_.fade(e);
    for (int i = 3; i; i--) c_.fill(bar.in(-i * 2.f), 0, 28 + i * 2.f, .2f);
    c_.fill(bar, cRaised, 28);
    hit(bar, idOf(96), [] {}, (LPCWSTR)IDC_ARROW);
    float x = bar.x + 24;
    c_.text(what, {x, bar.y, 200, 55}, {14, 600});
    x += c_.measure(what, {14, 600}) + 20;
    int n = 0;
    for (auto& b : bs) {
        float bw = c_.measure(b.label, {13.5f, 500}) + 58;
        int id = idOf(97, n++);
        float t = anim(id, hot(id) ? 1 : 0);
        Box k{x, bar.y + 10, bw, 36};
        c_.fill(k, mixColor(cRaised2, b.danger ? cBad : 0x333333u, t), 18);
        c_.icon(b.icon, k.x + 16, k.y + 10, 16, b.danger && t < .5f ? cBad : cInk, 2.1f);
        c_.text(b.label, {k.x + 40, k.y, bw - 50, 35}, {13.5f, 500, b.danger && t < .5f ? cBad : cInk});
        hit(k, id, b.act);
        tip(std::wstring(b.label) + L"  " + b.tipText);
        x += bw + 8;
    }
    iconButton(bar.right() - 46, bar.y + 10, IClose, idOf(98), [this] { selected_.clear(); dirty(); });
    tip(L"Dejar de seleccionar  Esc");
    c_.fade(1);
}

void Gallery::scrollbar(Box b) {
    if (scrollMax_ <= 0) return;
    float h = std::max(40.f, b.h * b.h / (b.h + scrollMax_)), y = b.y + 3 + (b.h - 6 - h) * std::clamp(scroll_ / scrollMax_, 0.f, 1.f);
    int id = idOf(11);
    c_.fill({b.right() - 8, y, 4, h}, hot(id) || pressed_ == id ? cDim : cLine2, 2);
    Hit k{{b.right() - 12, b.y, 12, b.h}, id, nullptr, nullptr, nullptr, (LPCWSTR)IDC_ARROW, L""};
    k.drag = [this, b, h](float, float my, int) { scrollTo_ = scroll_ = std::clamp((my - b.y - h / 2) / (b.h - h), 0.f, 1.f) * scrollMax_; };
    hits_.push_back(k);
}

void Gallery::timeline(Box b) {
    const float labels = 150, th = 46, lane = 28;
    auto& info = clip_->info;
    double dur = std::max(.1, info.duration);
    Box t{b.x + labels, b.y, b.w - labels - 6, b.h};
    auto at = [&](double s) { return t.x + (float)(s / dur) * t.w; };
    c_.text(L"Recorte", {b.x, b.y, labels - 10, th}, {13.5f, 500, cMute});

    int n = std::max(4, (int)std::lround(t.w / 78));
    if ((int)strip_.size() != n) {
        strip_.assign(n, nullptr);
        stripSerial_++;
        work_.dropStrips();
        for (int i = 0; i < n; i++) work_.add({Work::Strip, clip_->f.path, L"", dur * (i + .5) / n, 0, i, n, stripSerial_});
    }
    c_.fill({t.x, t.y, t.w, th}, cRaised);
    for (int i = 0; i < n; i++) if (strip_[i]) {
        Box to{t.x + t.w * i / n, t.y, t.w / n + .5f, th};
        float sw = 160, sh = 92, k = std::min(sw / to.w, sh / to.h);
        c_.image(strip_[i].Get(), to, Box{(sw - to.w * k) / 2, (sh - to.h * k) / 2, to.w * k, to.h * k});
    }

    for (size_t i = 0; i < info.audio.size() && i < 6; i++) {
        float y = t.y + th + 8 + lane * i, mid = y + 13;
        bool on = player_.trackOn((int)i);
        int id = idOf(30, (int)i);
        toggle(b.x, y + 3, on, id, nullptr);
        c_.text(widen(info.audio[i].name.empty() ? "Pista " + std::to_string(i + 1) : info.audio[i].name), {b.x + 46, y, labels - 54, 25}, {13.5f, 500, on ? cInk : cDim});
        hit({b.x, y, labels - 6, 26}, id, [this, i] { player_.setTrack((int)i, !player_.trackOn((int)i)); dirty(); });
        c_.fill({t.x, mid - .5f, t.w, 1}, cLine);
        uint32_t color = i == 0 ? cInk : 0x8F8F8F;
        float a = anim(id + 50, on ? 1 : .25f);
        for (int k = 0; k < (int)(t.w / 4); k++) {
            float v = player_.level((int)i, dur * k * 4 / t.w, dur * (k + 1) * 4 / t.w);
            if (v < 0) break;
            float h = std::sqrt(v) * 22;
            if (h > 1.4f) c_.fill({t.x + k * 4, mid - h / 2, 2.4f, h}, color, 1, a);
        }
    }

    float xa = at(a_), xb = at(b_);
    c_.fill({t.x, t.y, xa - t.x, th}, cBg, 0, .82f);
    c_.fill({xb, t.y, t.right() - xb, th}, cBg, 0, .82f);
    c_.fill({xa, t.y, xb - xa, 2}, cOn);
    c_.fill({xa, t.y + th - 2, xb - xa, 2}, cOn);
    float xp = at(player_.position());
    c_.fill({xp - .75f, t.y - 4, 1.5f, b.h + 4}, cOn);
    c_.circle(xp, t.y - 4, 3.5f, cOn);
    for (float x : {xa, xb}) {
        c_.fill({x - 6, t.y - 3, 12, th + 6}, cOn, 6);
        c_.line(x, t.y + 16, x, t.y + th - 16, 0x8A8A8A, 1.5f);
    }

    auto time = [t, dur](float x) { return std::clamp((double)(x - t.x) / t.w, 0.0, 1.0) * dur; };
    Hit all{{t.x - 4, t.y - 6, t.w + 8, b.h + 6}, idOf(31), nullptr, nullptr, nullptr, (LPCWSTR)IDC_HAND, L""};
    auto scrub = [this](int phase, double to) {
        if (phase == 0) {
            resume_ = player_.playing();
            player_.play(false);
        }
        if (phase < 2) player_.seek(to);
        else if (resume_) player_.play(true);
    };
    all.drag = [this, time, scrub](float x, float, int p) { scrub(p, std::clamp(time(x), a_, std::max(a_, b_ - .03))); };
    hits_.push_back(all);
    Hit ha{{xa - 15, t.y - 2, 30, th + 4}, idOf(32), nullptr, nullptr, nullptr, (LPCWSTR)IDC_SIZEWE, L""}, hb = ha;
    // A cut can only begin where the encoder left a complete picture: every half second.
    ha.drag = [this, time, scrub](float x, float, int p) {
        double want = time(x), best = a_, d = 1e9;
        for (double k : clip_->info.keys) if (k <= b_ - 1 && std::abs(k - want) < d) d = std::abs(k - want), best = k;
        if (p == 1) a_ = best;
        scrub(p, a_);
    };
    hb.b.x = xb - 15;
    hb.id = idOf(33);
    hb.drag = [this, time, scrub, dur](float x, float, int p) {
        double want = std::round(time(x) * 10) / 10;
        if (p == 1) b_ = want > dur - .15 ? dur : std::max(want, std::min(dur, a_ + 1));
        if (p == 2) player_.seek(std::max(a_, b_ - 1.5));
        scrub(p, std::max(a_, b_ - .05));
    };
    hits_.push_back(ha);
    hits_.push_back(hb);
}

void Gallery::viewer(Box b) {
    auto i = clip_;
    float side = std::max(20.f, (b.w - 1560) / 2);
    b = {b.x + side, b.y + 2, b.w - side * 2, b.h - 2 - 20};
    arrive(0);
    float x = b.x;
    x += iconButton(x, b.y, IBack, idOf(20), [this] { closeClip(); }) + 8;
    tip(L"Volver  Esc");
    float r = b.right();
    r -= 36;
    iconButton(r, b.y, ITrash, idOf(21), [this, i] { removeClip(i); }, true);
    tip(L"Borrar de la PC  Supr");
    r -= 40;
    {
        int sid = idOf(30);
        bool fav = isFav(i->f.path);
        float h = anim(sid, hot(sid) ? 1 : 0);
        if (h > 0) c_.circle(r + 18, b.y + 18, 18, cRaised2, h);
        c_.icon(IStar, r + 9, b.y + 9, 18, fav ? cInk : mixColor(cMute, cInk, h), 1.9f, fav);
        hit({r, b.y, 36, 36}, sid, [this, i] { favorite({i}); });
        tip(fav ? L"Sacar de favoritos  F" : L"Favorito  F");
    }
    float w1 = c_.measure(L"Ver en la carpeta", {13.5f, 500}) + 58, w2 = c_.measure(L"Copiar", {13.5f, 500}) + 58;
    r -= w1 + 6;
    button(r, b.y, L"Ver en la carpeta", IFolder, idOf(22), [i] { showInFolder(i->f.path); });
    r -= w2 + 8;
    button(r, b.y, L"Copiar", ICopy, idOf(23), [this, i] { copy(i); });
    tip(L"Copiar para pegar en Discord  Ctrl+C");
    float w3 = c_.measure(L"Blur", {13.5f, 500}) + 58;
    r -= w3 + 8;
    button(r, b.y, L"Blur", IBlur, idOf(29), [this, i] { openBlur(i); });
    tip(L"Blurear este clip  B");
    Box nb{x, b.y, r - x - 12, 36};
    bool editing = GetFocus() == name_;
    float ne = anim(idOf(24), editing ? 1 : hot(idOf(24)) ? .5f : 0);
    if (editing) c_.fill(nb, cRaised, 18);
    else if (ne > 0) c_.frame(nb, cLine2, 18, 1.5f, ne * 2 > 1 ? 1 : ne * 2);
    hit(nb, idOf(24), [this] { SetFocus(name_); SendMessageW(name_, EM_SETSEL, 0, -1); }, (LPCWSTR)IDC_IBEAM);
    place(name_, {nb.x + 16, nb.y + 2, nb.w - 32, 32}, !modal());

    float tl = 46 + 8 + 28 * std::min<size_t>(6, i->info.audio.size()), pan = 22 + tl + 12 + 36 + 18;
    Box v{b.x, b.y + 48, b.w, b.h - 48 - 12 - pan};
    arrive(2);
    c_.fill(v, cPanel, 22);
    Box room = v;
    float k = std::min(room.w / i->info.width, room.h / i->info.height);
    vidW_ = i->info.width * k;
    vidH_ = i->info.height * k;
    Box pic{v.x + (v.w - vidW_) / 2, v.y + (v.h - vidH_) / 2, vidW_, vidH_};
    c_.video(pic, vidW_ > room.w - 40 ? 24 : 0);
    auto flip = [this] {
        if (!player_.playing() && player_.position() >= b_ - .05) player_.seek(a_);
        player_.play(!player_.playing());
        dirty();
    };
    hit(pic, idOf(25), flip, (LPCWSTR)IDC_ARROW);

    Box p{b.x, v.bottom() + 12, b.w, pan};
    arrive(4);
    c_.fill(p, cPanel, 22);
    timeline({p.x + 22, p.y + 22, p.w - 44, tl});
    float y = p.bottom() - 18 - 36;
    float bw = button(p.x + 18, y, player_.playing() ? L"Pausar" : L"Reproducir", player_.playing() ? IPause : IPlay, idOf(26), flip, false, 136);
    tip(L"Espacio");
    c_.text(lengthText(std::floor(player_.position())) + L" de " + lengthText(i->info.duration), {p.x + 18 + bw + 14, y, 130, 35}, {13.5f, 500});
    bool cut = a_ > .01 || b_ < i->info.duration - .01;
    r = p.right() - 18;
    std::wstring info;
    if (cut) {
        float m = c_.measure(L"Guardar como clip nuevo", {13.5f, 600}) + 34, o = c_.measure(L"Reemplazar", {13.5f, 500}) + 34;
        if (busy_) {
            c_.text(L"Guardando...", {r - 140, y, 134, 35}, {13.5f, 500, cInk, 2});
            r -= 150;
        } else {
            button(r - m, y, L"Guardar como clip nuevo", -1, idOf(27), [this] { saveCut(false); }, true);
            button(r - m - 8 - o, y, L"Reemplazar", -1, idOf(28), [this] { saveCut(true); });
            r -= m + o + 24;
        }
        double part = (b_ - a_) / std::max(.1, i->info.duration);
        info = L"Queda en " + decimal(b_ - a_, 1) + L" s, " + sizeText((uint64_t)(i->f.bytes * part));
    } else {
        int mbps = i->info.duration > .5 ? (int)std::lround(i->f.bytes * 8 / i->info.duration / 1e6) : 0;
        info = std::to_wstring(i->info.height) + L"p a " + std::to_wstring((int)std::lround(i->info.fps)) + L" fps, " + (i->info.hevc ? L"H.265, " : L"H.264, ") +
               (mbps ? std::to_wstring(mbps) + L" Mbps, " : L"") + sizeText(i->f.bytes);
    }
    float ix = p.x + 18 + bw + 144;
    c_.text(info, {ix, y, r - ix - 6, 35}, {13, 400, cMute, 2});
    settle();
}

void Gallery::settings(Box b) {
    float w = std::min(780.f, b.w - 68), x = std::round(b.x + (b.w - w) / 2), R = x + w - 22, y = b.y + 20 - scroll_;
    c_.clip(b);
    int order = 0;
    struct Row { std::wstring name, help; bool bad; std::function<void(float)> control; };
    // `control` receives the middle of its row.
    auto section = [&](const wchar_t* title, const wchar_t* sub, std::vector<Row> rows) {
        arrive(order++);
        c_.text(title, {x + 6, y, w, 24}, {15, 600, cInk, 0, false, -.01f, true});
        y += 28;
        if (*sub) {
            c_.text(sub, {x + 6, y, w, 20}, {14, 400, cMute});
            y += 24;
        }
        y += 8;
        float h = 0;
        for (auto& r : rows) h += r.help.empty() ? 60 : 70;
        c_.fill({x, y, w, h}, cPanel, 22);
        for (size_t n = 0; n < rows.size(); n++) {
            auto& r = rows[n];
            float rh = r.help.empty() ? 60 : 70, mid = y + rh / 2;
            if (n) c_.fill({x + 22, y, w - 44, 1}, cLine);
            if (r.help.empty()) c_.text(r.name, {x + 22, y, w * .5f, rh - 1}, {14.5f, 600});
            else {
                c_.text(r.name, {x + 22, mid - 20, w * .54f, 20}, {14.5f, 600});
                c_.text(r.help, {x + 22, mid, w * .54f, 19}, {13, 400, r.bad ? cBad : cMute});
            }
            r.control(mid);
            y += rh;
        }
        settle();
        y += 32;
    };
    auto sw = [&](const wchar_t* name, const wchar_t* help, bool* v, int id) {
        return Row{name, help, false, [=, this](float mid) { toggle(R - 36, mid - 10, *v, idOf(40, id), [this, v] { *v = !*v; changed(); }); }};
    };
    auto push = [&](const std::wstring& name, const std::wstring& help, const std::wstring& label, int id, std::function<void()> click) {
        return Row{name, help, false, [=, this](float mid) { float bw = c_.measure(label, {13.5f, 500}) + 34; button(R - bw, mid - 18, label, -1, id, click); }};
    };

    uint64_t bytes = (uint64_t)set_.bitrate() / 8 * set_.seconds + 192000ull * std::count_if(set_.sources.begin(), set_.sources.end(), [](const Source& s) { return s.isSound(); }) * (set_.seconds + 6);
    section(L"Clipear", L"", {
        {L"Tecla", keyBad_ ? L"Esa tecla la usa otro programa. Elegí otra." : L"Funciona con el juego en primer plano.", keyBad_, [=, this](float mid) {
            std::wstring kn = binding_ ? L"Tocá una tecla" : keyName(set_.key, set_.mods);
            Box k{R - 156, mid - 18, 156, 36};
            c_.fill(k, mixColor(cRaised, cRaised2, anim(idOf(41), hot(idOf(41)) ? 1 : 0)), 18);
            if (binding_) c_.frame(k, cOn, 18, 1.5f);
            c_.text(kn, {k.x, k.y, k.w, 35}, {13.5f, 500, cInk, 1});
            hit(k, idOf(41), [this] {
                binding_ = true;
                keyBad_ = false;
                SetFocus(wnd_);
                if (HWND r = FindWindowW(kRecorderClass, nullptr)) SendMessageTimeoutW(r, RM_KEYOFF, 0, 0, SMTO_ABORTIFHUNG, 1000, nullptr);
                dirty();
            });
        }},
        {L"Cuánto guarda", L"Lo que pasó antes de tocar la tecla.", false, [=, this](float mid) { segments<int>(R, mid - 18, idOf(42), {{15, L"15 s"}, {30, L"30 s"}, {60, L"1 min"}, {120, L"2 min"}}, set_.seconds, [this](int v) { set_.seconds = v; changed(); }); }},
        sw(L"Estirar a 16:9", L"Los juegos en 4:3 se guardan como se ven en tu pantalla.", &set_.stretch, 2),
        sw(L"Sonido al clipear", L"", &set_.beep, 1),
    });

    // How the video is compressed. A look picks everything at once; each row can then be changed by hand.
    struct Look { const wchar_t* name; int mbps, rate, cq, preset, codec, audio; const wchar_t* help; };
    static const Look looks[] = {
        {L"Liviano", 12, 0, 21, 0, 0, 128, L"Archivos chicos y poca RAM. Para mandar por Discord."},
        {L"Equilibrado", 0, 0, 21, 1, 0, 192, L"Lo de siempre: buena imagen sin pesar de más."},
        {L"Alta", 50, 0, 21, 2, 0, 256, L"Más detalle en movimientos rápidos y en el humo o el pasto."},
        {L"Edición", 120, 2, 18, 2, 0, 320, L"Calidad constante y audio al máximo, para editar."},
    };
    int look = -1;
    for (int k = 0; k < 4; k++) {
        const Look& l = looks[k];
        if (set_.mbps == l.mbps && set_.rate == l.rate && (l.rate != 2 || set_.cq == l.cq) && set_.preset == l.preset && set_.codec == l.codec && set_.audioKbps == l.audio) look = k;
    }
    auto seg = [&](const std::wstring& name, const std::wstring& help, int id, std::vector<std::pair<int, std::wstring>> o, int* v) {
        return Row{name, help, false, [=, this](float mid) { segments<int>(R, mid - 18, idOf(id), o, *v, [this, v](int x) { *v = x; changed(); }); }};
    };
    std::wstring now = L"Todavía no grabó nada con esta ventana abierta.";
    if (live_ && live_->outW > 0) {
        std::string e = live_->encoder;
        std::wstring chip = e.find("nvenc") != std::string::npos ? L"NVIDIA (NVENC)" : e.find("amf") != std::string::npos ? L"AMD (AMF)" : e.find("_mf") != std::string::npos ? L"Windows" : L"de prueba";
        now = L"Ahora: " + chip + (e.find("hevc") != std::string::npos ? L", H.265, " : L", H.264, ") + std::to_wstring(live_->outW) + L"x" + std::to_wstring(live_->outH) + L" a " + std::to_wstring(live_->outFps) + L" fps.";
    }
    std::vector<Row> q = {
        {L"Perfil", look >= 0 ? looks[look].help : L"A tu medida: lo que elegiste abajo.", false, [=, this](float mid) {
            segments<int>(R, mid - 18, idOf(200), {{0, looks[0].name}, {1, looks[1].name}, {2, looks[2].name}, {3, looks[3].name}}, look, [this](int k) {
                const Look& l = looks[k];
                set_.mbps = l.mbps;
                set_.rate = l.rate;
                set_.cq = l.cq;
                set_.preset = l.preset;
                set_.codec = l.codec;
                set_.audioKbps = l.audio;
                changed();
            });
        }},
        seg(L"Resolución", L"Nunca graba más grande que tu pantalla.", 43, {{720, L"720p"}, {1080, L"1080p"}, {1440, L"1440p"}, {2160, L"4K"}, {0, L"Nativa"}}, &set_.height),
        seg(L"Fps", L"Más que los Hz de tu monitor no suma. 120 o más, ideal para blur.", 44, {{30, L"30"}, {60, L"60"}, {120, L"120"}, {144, L"144"}, {240, L"240"}}, &set_.fps),
        {L"Bitrate", (set_.mbps ? L"" : L"Auto: " + std::to_wstring(set_.autoMbps()) + L" Mbps. ") + L"Usa unos " + sizeText(bytes) + L" de RAM.", false, [=, this](float mid) {
            std::vector<std::pair<int, std::wstring>> o = {{0, L"Auto"}, {20, L"20"}, {35, L"35"}, {50, L"50"}, {80, L"80"}, {120, L"120"}};
            bool other = std::none_of(o.begin(), o.end(), [&](auto& p) { return p.first == set_.mbps; });
            o.push_back({-1, other ? std::to_wstring(set_.mbps) + L" Mbps" : L"Otro"});
            segments<int>(R, mid - 18, idOf(201), o, other ? -1 : set_.mbps, [this](int v) {
                if (v >= 0) {
                    set_.mbps = v;
                    changed();
                    return;
                }
                ask(L"¿Cuántos Mbps?", std::to_wstring(set_.mbps ? set_.mbps : set_.autoMbps()), L"Guardar", [this](std::wstring t) {
                    int m = _wtoi(t.c_str());
                    if (m < 2 || m > 300) {
                        toast(L"Elegí un número entre 2 y 300");
                        return;
                    }
                    set_.mbps = m;
                    changed();
                });
            });
        }},
        seg(L"Control del bitrate", set_.rate == 0 ? L"Variable: gasta más en las escenas movidas y menos en las quietas." : set_.rate == 1 ? L"Constante: siempre el mismo. Lo que piden algunos editores." : L"Calidad constante: la imagen nunca baja. El bitrate es el tope.",
            202, {{0, L"Variable"}, {1, L"Constante"}, {2, L"Calidad constante"}}, &set_.rate),
    };
    if (set_.rate == 2) q.push_back(seg(L"Nivel de calidad", L"Más bajo, mejor imagen. 18 es casi igual al original.", 203, {{16, L"16"}, {18, L"18"}, {21, L"21"}, {24, L"24"}, {28, L"28"}}, &set_.cq));
    q.push_back(seg(L"Preset", L"Lo hace el chip de video: ninguno le saca FPS al juego.", 204, {{0, L"Rápido"}, {1, L"Equilibrado"}, {2, L"Calidad"}}, &set_.preset));
    q.push_back(seg(L"Formato", set_.codec ? L"H.265: misma imagen, 30% menos peso. Discord web no lo abre." : L"H.264: se reproduce en todos lados, Discord incluido.", 205, {{0, L"H.264"}, {1, L"H.265"}}, &set_.codec));
    q.push_back(seg(L"Codificador", now, 206, {{0, L"Automático"}, {1, L"NVIDIA"}, {2, L"AMD"}, {3, L"Windows"}}, &set_.encoder));
    q.push_back(seg(L"Audio", L"Por pista. 192 alcanza; 320 para editar.", 207, {{128, L"128"}, {192, L"192"}, {256, L"256"}, {320, L"320 kbps"}}, &set_.audioKbps));
    section(L"Calidad de grabación", L"Vale desde el próximo clip. Si algo no lo soporta tu placa, Killcam usa lo más cercano.", q);
    if (!set_.never.empty()) {
        std::vector<Row> rows;
        int n = 0;
        for (auto& exe : set_.never) {
            std::wstring e = exe;
            rows.push_back(push(exe, L"No se graba aunque ocupe toda la pantalla.", L"Olvidar", idOf(45, n++), [this, e] { std::erase(set_.never, e); changed(); }));
        }
        section(L"Lo que no se graba nunca", L"", rows);
    }
    section(L"Aplicación", L"", {
        {L"Iniciar con Windows", L"Arranca solo el grabador, sin ventana.", false, [=, this](float mid) { toggle(R - 36, mid - 10, boot_, idOf(47), [this] { boot_ = !boot_; startWithWindows(boot_); dirty(); }); }},
        sw(L"Cerrar esta ventana al jugar", L"Así, mientras jugás, solo queda el grabador.", &set_.hide, 6),
        push(L"Carpeta de los clips", root_, L"Abrir carpeta", idOf(46), [this] { ShellExecuteW(nullptr, L"open", root_.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }),
        push(L"Probar la grabación", L"Graba 5 segundos de la pantalla.", L"Hacer prueba", idOf(48), [this] {
            if (HWND r = FindWindowW(kRecorderClass, nullptr)) {
                PostMessageW(r, RM_TEST, 0, 0);
                toast(L"Grabando la pantalla. En unos segundos aparece en Clips.");
            } else toast(L"El grabador no está abierto");
        }),
        push(L"Registro", L"Qué placa usa, cómo rinde y qué falló, si falló algo.", L"Ver registro", idOf(49), [] { ShellExecuteW(nullptr, L"open", logPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL); }),
        push(L"Primeros pasos", L"Los tres pasos del principio: qué grabar, la tecla y una prueba.", L"Ver otra vez", idOf(56), [this] { welcome_ = 0; welcomeAt_ = now100(); dirty(); }),
    });

    // New versions, from the project's page on GitHub.
    auto& up = *update_;
    int us = up.state;
    std::wstring upHelp = us == UpdateState::Checking ? L"Buscando..."
        : us == UpdateState::Available ? L"Hay una versión nueva: " + up.release.version + L"."
        : us == UpdateState::Latest ? L"Tenés la última."
        : us == UpdateState::Failed && up.manual ? L"No pude fijarme: " + widen(up.error) + L"."
        : us == UpdateState::Installing ? L"Descargando, " + std::to_wstring((int)(up.progress * 100)) + L"%. Después se abre sola."
        : us == UpdateState::InstallFailed ? L"No se pudo actualizar: " + widen(up.error) + L"."
        : L"Fijate si hay una versión nueva.";
    section(L"Actualizaciones", L"", {
        {L"Buscar versiones nuevas solo", L"Una vez por día, en GitHub. No se manda nada tuyo.", false, [=, this](float mid) {
            toggle(R - 36, mid - 10, prefs_.autoUpdate, idOf(57), [this] { prefs_.autoUpdate = !prefs_.autoUpdate; prefs_.save(); dirty(); });
        }},
        {std::wstring(L"Versión ") + widen(VERSION_TEXT), upHelp, (us == UpdateState::Failed && up.manual) || us == UpdateState::InstallFailed, [=, this](float mid) {
            if (us == UpdateState::Checking || us == UpdateState::Installing) return;
            bool get = us == UpdateState::Available || us == UpdateState::InstallFailed;
            std::wstring label = get ? L"Actualizar a " + update_->release.version : L"Buscar ahora";
            float bw = c_.measure(label, {13.5f, get ? 600 : 500}) + 34;
            button(R - bw, mid - 18, label, -1, idOf(58), [this, get] { if (get) startUpdate(); else checkUpdate(true); }, get);
        }},
    });

    // What Killcam costs right now. Everything it runs is added up: recorder, this window and the blur.
    auto stat = [&](const std::wstring& name, const std::wstring& help, const std::wstring& value) {
        return Row{name, help, false, [=, this](float mid) { c_.text(value, {R - 200, mid - 14, 200, 28}, {15, 600, cInk, 2}); }};
    };
    auto pct = [](double v) { return v < 0 ? std::wstring(L"Midiendo...") : v < .95 && v > 0 ? std::wstring(L"Menos de 1%") : std::to_wstring((int)std::lround(v)) + L"%"; };
    std::wstring gpuNote = usageNow_.gpu < 0 ? L"Windows no lo informa en esta PC." : L"El motor de la placa que más usa.";
    section(L"Rendimiento", L"Lo que usa Killcam en este momento, sumando todo lo suyo.", {
        stat(L"Procesador", L"Grabador, ventana y blur juntos.", pct(usageNow_.cpu)),
        stat(L"Placa de video", gpuNote, usageNow_.gpu < 0 && usageNow_.cpu >= 0 ? L"—" : pct(usageNow_.gpu)),
        stat(L"Codificador de video", L"Un chip aparte: no le saca FPS al juego.", usageNow_.encode < 0 && usageNow_.cpu >= 0 ? L"—" : pct(usageNow_.encode)),
        stat(L"Memoria", L"La mayor parte es el clip guardado en RAM.", usageNow_.ram ? sizeText(usageNow_.ram) : usageNow_.cpu >= 0 ? L"—" : L"Midiendo..."),
    });

    // Every key the window understands.
    auto keyRow = [&](const std::wstring& name, const std::wstring& keys) {
        return Row{name, L"", false, [=, this](float mid) {
            float kw = c_.measure(keys, {13, 600}) + 24;
            Box k{R - kw, mid - 15, kw, 30};
            c_.fill(k, cRaised2, 9);
            c_.text(keys, {k.x, k.y, k.w, 29}, {13, 600, cInk, 1});
        }};
    };
    section(L"Atajos de teclado", L"F1 te trae acá.", {
        keyRow(L"Clipear, desde el juego", keyName(set_.key, set_.mods)),
        keyRow(L"Estudio, Clips, Blur, Configuración", L"Ctrl + 1  2  3  4"),
        keyRow(L"Buscar un clip", L"Ctrl + F"),
        keyRow(L"Seleccionar varios clips", L"Ctrl + clic, Shift + clic"),
        keyRow(L"Seleccionar todos", L"Ctrl + A"),
        keyRow(L"Favorito", L"F"),
        keyRow(L"Blurear", L"B"),
        keyRow(L"Copiar para pegar en Discord", L"Ctrl + C"),
        keyRow(L"Borrar de la PC", L"Supr"),
        keyRow(L"Reproducir o pausar", L"Espacio"),
        keyRow(L"Adelantar o atrasar un segundo (con Shift, cinco)", L"Izquierda, Derecha"),
        keyRow(L"Clip anterior o siguiente", L"Arriba, Abajo"),
        keyRow(L"Volver o dejar de seleccionar", L"Esc"),
    });
    c_.text(std::wstring(L"Versión ") + widen(VERSION_TEXT), {x, y - 18, w, 20}, {12.5f, 400, cDim, 1});
    y += 20;
    c_.unclip();
    scrollMax_ = std::max(0.f, y + scroll_ - b.y - b.h);
    if (scrollToEnd_) {
        scrollToEnd_ = false;
        scrollTo_ = scrollMax_;
    }
    scrollbar(b);
}

// The dial draws itself, its last quarter comes out, "killcam" unfolds from it, and the app takes its place.
void Gallery::playIntro(Box all) {
    auto phase = [&](float from, float len) { return std::clamp((intro_ - from) / len, 0.f, 1.f); };
    auto out = [](float t) { return 1 - std::pow(1 - t, 4.f); };
    auto both = [](float t) { return t < .5f ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3.f) / 2; };
    float show = out(phase(0, .4f)), drawn = both(phase(.05f, .95f)), open = both(phase(1.02f, .64f)) - both(phase(2.1f, .46f)), leave = std::pow(phase(2.62f, .36f), 3.f);
    Style word{54, 600, cInk, 0, false, -.03f, true};
    float full = c_.measure(L"killcam", word) + 34, w = full * open, size = 92 * (1 + .5f * leave);
    float left = (all.w - 92 - w) / 2, cx = left + 46, cy = all.h / 2;
    c_.fill(all, cBg);
    if (w > 1) {
        c_.clip({left + 92, cy - 60, w, 120});
        c_.fade(open);
        c_.text(L"killcam", {left + 92 + 24 - (1 - open) * full * .4f, cy - 50, full, 96}, word);
        c_.unclip();
    }
    c_.fade(1);
    c_.mark(cx - size / 2, cy - size / 2, size, show * (1 - leave), drawn);
    moving_ = true;
}

void Gallery::paint() {
    if (painting_ || IsIconic(wnd_)) return;
    painting_ = true;
    int64_t now = now100();
    dt_ = std::min(.05f, (now - last_) / 1e7f);
    last_ = now;
    frame_++;
    dirty_ = moving_ = false;
    if (intro_ >= 0) {
        intro_ += dt_;
        if (intro_ > 3.02f) {
            intro_ = -1;
            entered_ = booted_ = welcomeAt_ = now;
        }
    }

    if (player_.isOpen()) {
        if (view_ == Clip && player_.playing() && player_.position() >= b_ - .01) player_.seek(a_);
        if (preview_ && player_.position() >= over_->info.duration - .02) player_.seek(0);
        if (auto f = player_.picture()) c_.setVideo(f.get(), vidW_, vidH_);
        moving_ = moving_ || player_.playing() || !c_.hasVideo() || (view_ == Clip && !player_.soundReady() && !clip_->info.audio.empty());
    }
    scrollTo_ = std::clamp(scrollTo_, 0.f, scrollMax_);
    if (std::abs(scrollTo_ - scroll_) > .4f) {
        scroll_ += (scrollTo_ - scroll_) * std::min(1.f, dt_ * 18);
        moving_ = true;
    } else scroll_ = scrollTo_;

    hits_.clear();
    c_.begin(cBg);
    Box all{0, 0, c_.width(), c_.height()}, main{0, kBar, all.w, all.h - kBar};
    if (view_ != Clip || intro_ >= 0) place(name_, {}, false);
    if (!clipsView() || intro_ >= 0) place(search_, {}, false);
    if (sheet_ != Ask) place(field_, {}, false);
    if (view_ == Studio && intro_ < 0) look();
    if (intro_ >= 0) playIntro(all);
    else {
        if (view_ == Clip) viewer(main);
        else if (view_ == Config) settings(main);
        else if (view_ == Studio) studio(main);
        else if (view_ == Blur) blurPage(main);
        else list(main);
        settle();
        float t = booted_ ? std::clamp((now - booted_) / 5.6e6f, 0.f, 1.f) : 1;
        if (t < 1) moving_ = true;
        topbar({0, 0, all.w, kBar}, 1 - std::pow(1 - t, 4.f));
    }

    bool bar = intro_ < 0 && clipsView() && !selected_.empty();
    if (bar) selectionBar(all);
    // Every message shows up here, the recorder's too: one line, or a bold line and a quieter one under it.
    if (toastUntil_ > now && intro_ < 0) {
        float t = anim(idOf(90), 1, 16);
        Style st{14, toastSub_.empty() ? 400 : 600}, ss{13, 400, cMute};
        float uw = undo_ ? c_.measure(toastLabel_, {13.5f, 600}) + 34 : 0, room = std::min(640.f, all.w - 120 - uw);
        float tw = std::min(std::max(c_.measure(toast_, st), toastSub_.empty() ? 0 : c_.measure(toastSub_, ss)) + 2, room), w = tw + 48 + (undo_ ? uw - 8 : 0);
        float h = toastSub_.empty() ? 48 : 64;
        Box b{std::round((all.w - w) / 2), (view_ == Clip ? 122 : view_ == Studio ? all.h - 300 : all.h - 24 - h - (bar ? 70 : 0)) + (1 - t) * 8, w, h};
        if (view_ == Studio) b.x = std::round((all.w - std::clamp(all.w * .25f, 280.f, 340.f) - w) / 2);  // over the picture, not over the dials
        c_.fade(t);
        c_.fill(b, cRaised2, 24);
        if (toastSub_.empty()) c_.text(toast_, {b.x + 24, b.y, tw + 2, 47}, st);
        else {
            c_.text(toast_, {b.x + 24, b.y + 11, tw + 2, 21}, st);
            c_.text(toastSub_, {b.x + 24, b.y + 32, tw + 2, 20}, ss);
        }
        hit(b, idOf(91), [] {}, (LPCWSTR)IDC_ARROW);
        if (undo_) button(b.right() - uw - 6, b.y + (h - 36) / 2, toastLabel_, -1, idOf(92), [this] { auto f = undo_; if (f) f(); }, true, 0, 36);
        c_.fade(1);
    }
    if (intro_ < 0) {
        drawSheet(all);
        drawPopup(all);
        if (welcome_ >= 0) drawWelcome(all);
        drawTip(all);
    }
    if (!c_.end()) {
        for (auto& i : items_) i->thumb.Reset(), i->ready = false;
        picture_.Reset();
        icons_.clear();
        for (auto& c : choices_) c.shot.Reset();
        loadLayers();
        strip_.clear();
        dirty_ = true;
    }
    // Thumbnails that scrolled away long ago give their memory back.
    size_t held = 0;
    for (auto& i : items_) held += i->thumb != nullptr;
    if (held > 180) {
        std::vector<Item*> v;
        for (auto& i : items_) if (i->thumb && i->drawn + 10 < frame_) v.push_back(i.get());
        std::sort(v.begin(), v.end(), [](auto* a, auto* b) { return a->drawn < b->drawn; });
        for (size_t k = 0; k < v.size() && held > 140; k++, held--) v[k]->thumb.Reset();
    }

    int was = hover_;
    hover_ = 0;
    if (!drag_) for (auto& h : hits_) if (h.b.has(mx_, my_)) hover_ = h.id;
    if (drag_) hover_ = pressed_;
    if (was != hover_) {
        dirty_ = true;
        tipSince_ = now;
    }
    painting_ = false;
}

// ------------------------------------------------------------ first time, updates, tips

// A short label under whatever the mouse rests on: what it does and its key.
void Gallery::drawTip(Box all) {
    const Hit* h = nullptr;
    if (!pressed_ && !drag_ && menu_.empty())
        for (auto& x : hits_) if (x.id == hover_ && !x.tip.empty()) h = &x;
    int64_t since = now100() - tipSince_;
    if (h && since < kSecond / 2) moving_ = true;  // look again when it is time
    float e = anim(idOf(99), h && since >= kSecond / 2 ? 1 : 0, 22);
    if (h) tipId_ = h->id;
    if (e <= 0 || !h) return;
    Style st{12.5f, 500, cInk};
    float w = c_.measure(h->tip, st) + 24, ht = 30;
    float x = std::clamp(h->b.x + h->b.w / 2 - w / 2, 8.f, all.w - w - 8), y = h->b.bottom() + 8;
    if (y + ht > all.h - 8) y = h->b.y - ht - 8;
    c_.fade(e);
    c_.fill({x, y + (1 - e) * 4, w, ht}, 0x2E2E2E, 10);
    c_.text(h->tip, {x, y + (1 - e) * 4, w, ht - 1}, {12.5f, 500, cInk, 1});
    c_.fade(1);
}

void Gallery::drawWelcome(Box all) {
    float t = std::clamp((now100() - welcomeAt_) / 3.2e6f, 0.f, 1.f), e = 1 - std::pow(1 - t, 3.f);
    if (t < 1) moving_ = true;
    c_.fill(all, cBg, 0, .88f * e);
    hit(all, idOf(180), [] {}, (LPCWSTR)IDC_ARROW);  // nothing under it can be touched
    float w = std::min(780.f, all.w - 80), h = std::min(540.f, all.h - 60);
    Box p{std::round((all.w - w) / 2), std::round((all.h - h) / 2 + (1 - e) * 14), w, h};
    c_.fade(e);
    c_.fill(p, cPanel, 28);
    hit(p, idOf(181), [] {}, (LPCWSTR)IDC_ARROW);
    for (int k = 0, dx = 0; k < 3; k++) {  // where we are: the current step is the long one
        float dw = anim(idOf(190, k), k == welcome_ ? 22.f : 6.f, 16);
        c_.fill({p.x + 36 + dx, p.y + 34, dw, 6}, k <= welcome_ ? cOn : cLine2, 3);
        dx += (int)std::round(dw) + 8;
    }
    float x = p.x + 36, cw = w - 72, y = p.y + 64;
    auto title = [&](const std::wstring& a, const std::wstring& b) {
        c_.text(a, {x, y, cw, 40}, {28, 700, cInk, 0, false, -.02f, true});
        c_.text(b, {x, y + 42, cw, 22}, {14.5f, 400, cMute});
        y += 88;
    };
    if (welcome_ == 0) {
        title(L"¿Qué querés clipear?", L"Después lo cambiás cuando quieras desde el Estudio.");
        struct Opt { Icon icon; const wchar_t *name, *help; };
        static const Opt opts[] = {
            {IPad, L"Cualquier juego", L"Killcam se da cuenta solo de qué estás jugando. Es lo recomendado."},
            {IScreen, L"Toda la pantalla", L"El monitor entero, con lo que haya adelante."},
            {IWindow, L"Un juego en particular", L"Lo elegís de la lista de lo que tenés abierto."},
        };
        float ow = (cw - 24) / 3, oh = std::min(190.f, p.bottom() - 96 - y);
        for (int k = 0; k < 3; k++) {
            Box o{x + k * (ow + 12), y, ow, oh};
            int id = idOf(182, k);
            bool on = welcomeWhat_ == k;
            float hv = anim(id, hot(id) ? 1 : 0), s = anim(id + 100, on ? 1 : 0, 18);
            c_.fill(o, mixColor(cRaised, cRaised2, hv), 20);
            if (s > 0) c_.frame(o.in(1), cOn, 19, 2, s);
            c_.circle(o.x + 38, o.y + 40, 20, on ? cOn : cRaised2);
            c_.icon(opts[k].icon, o.x + 27, o.y + 29, 22, on ? cBg : cInk, 2);
            c_.text(opts[k].name, {o.x + 20, o.y + 74, o.w - 40, 22}, {15.5f, 600});
            c_.text(opts[k].help, {o.x + 20, o.y + 100, o.w - 40, o.h - 110}, {13, 400, cMute, 0, true});
            hit(o, id, [this, k] { welcomeWhat_ = k; dirty(); });
        }
    } else if (welcome_ == 1) {
        title(L"Tu tecla para clipear", L"Tocala en medio del juego y se guarda lo que acaba de pasar.");
        std::wstring kn = binding_ ? L"Tocá una tecla" : keyName(set_.key, set_.mods);
        float kw = std::max(200.f, c_.measure(kn, {30, 700}) + 64);
        Box k{std::round(p.x + (w - kw) / 2), y, kw, 92};
        c_.fill(k, cRaised2, 22);
        c_.fill({k.x, k.bottom() - 8, k.w, 8}, cRaised, 4, .6f);
        if (binding_) c_.frame(k, cOn, 22, 2);
        c_.text(kn, {k.x, k.y, k.w, 86}, {binding_ ? 20.f : 30.f, 700, cInk, 1});
        float bw = c_.measure(L"Cambiar tecla", {13.5f, 500}) + 34;
        button(std::round(p.x + (w - bw) / 2), k.bottom() + 16, L"Cambiar tecla", -1, idOf(183), [this] {
            binding_ = true;
            keyBad_ = false;
            SetFocus(wnd_);
            if (HWND r = FindWindowW(kRecorderClass, nullptr)) SendMessageTimeoutW(r, RM_KEYOFF, 0, 0, SMTO_ABORTIFHUNG, 1000, nullptr);
            dirty();
        });
        if (keyBad_) c_.text(L"Esa tecla la usa otro programa. Elegí otra.", {p.x, k.bottom() + 58, w, 20}, {13, 500, cBad, 1});
        float ry = k.bottom() + 76, R = x + cw;
        c_.text(L"Cuánto guarda", {x, ry, 300, 36}, {14.5f, 600});
        segments<int>(R, ry, idOf(184), {{15, L"15 s"}, {30, L"30 s"}, {60, L"1 min"}, {120, L"2 min"}}, set_.seconds, [this](int v) { set_.seconds = v; changed(); });
        c_.text(L"Fps", {x, ry + 50, 300, 36}, {14.5f, 600});
        segments<int>(R, ry + 50, idOf(185), {{60, L"60"}, {120, L"120, para blur"}}, set_.fps, [this](int v) { set_.fps = v; changed(); });
    } else {
        title(L"Probalo", L"Ya está grabando. No hace falta tener esta ventana abierta.");
        std::wstring key = keyName(set_.key, set_.mods);
        const std::wstring lines[] = {L"Abrí un juego.", L"Cuando pase algo bueno, tocá " + key + L".", L"El clip aparece en Clips, con cada sonido en su pista."};
        for (int k = 0; k < 3; k++) {
            c_.circle(x + 16, y + 16, 16, cRaised2);
            c_.text(std::to_wstring(k + 1), {x, y, 32, 31}, {14, 700, cInk, 1});
            c_.text(lines[k], {x + 48, y, cw - 48, 32}, {16, 500});
            y += 48;
        }
        float bw = c_.measure(L"Hacer una prueba de 5 segundos", {13.5f, 500}) + 34;
        button(x, y + 14, L"Hacer una prueba de 5 segundos", -1, idOf(186), [this] {
            if (HWND r = FindWindowW(kRecorderClass, nullptr)) {
                PostMessageW(r, RM_TEST, 0, 0);
                toast(L"Grabando la pantalla 5 segundos. Después aparece en Clips.");
            } else toast(L"El grabador no está abierto");
        });
        (void)bw;
    }
    // Back, skip and next.
    float fy = p.bottom() - 36 - 42;
    if (welcome_ < 2) {
        int id = idOf(187);
        float hv = anim(id, hot(id) ? 1 : 0);
        c_.text(L"Saltar", {x, fy, 80, 41}, {14, 500, mixColor(cMute, cInk, hv)});
        hit({x - 8, fy, 80, 42}, id, [this] { finishWelcome(); });
        tip(L"Esc");
    }
    std::wstring next = welcome_ == 2 ? L"Empezar" : L"Siguiente";
    float nw = c_.measure(next, {14, 600}) + 48;
    button(x + cw - nw, fy, next, -1, idOf(188), [this] {
        if (welcome_ < 2) {
            welcome_++;
            dirty();
        } else finishWelcome();
    }, true, nw, 42);
    tip(L"Enter");
    if (welcome_ > 0) {
        float bw = c_.measure(L"Atrás", {14, 500}) + 40;
        button(x + cw - nw - 8 - bw, fy, L"Atrás", -1, idOf(189), [this] { welcome_--; dirty(); }, false, bw, 42);
    }
    c_.fade(1);
}

void Gallery::finishWelcome() {
    if (binding_) key(VK_ESCAPE, false);
    int what = welcome_ >= 0 ? welcomeWhat_ : -1;
    welcome_ = -1;
    prefs_.welcomed = true;
    prefs_.save();
    // What was chosen goes first among the things that can be recorded.
    auto toFront = [this](int id) {
        auto& v = set_.sources;
        auto it = std::find_if(v.begin(), v.end(), [&](const Source& s) { return s.id == id; });
        if (it == v.end()) return;
        Source s = *it;
        v.erase(it);
        auto at = v.begin();
        while (at != v.end() && at->isLayer()) ++at;
        v.insert(at, s);
    };
    if (what == 0 || what == 1) {
        std::wstring primary;
        if (what == 1)
            EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT, LPARAM p) -> BOOL {
                MONITORINFOEXW i{};
                i.cbSize = sizeof i;
                if (GetMonitorInfoW(h, &i) && (i.dwFlags & MONITORINFOF_PRIMARY)) *(std::wstring*)p = i.szDevice;
                return TRUE;
            }, (LPARAM)&primary);
        Source::Kind kind = what == 0 ? Source::Auto : Source::Screen;
        auto it = std::find_if(set_.sources.begin(), set_.sources.end(), [&](const Source& s) { return s.kind == kind && (kind == Source::Auto || s.what == primary); });
        int id;
        if (it != set_.sources.end()) {
            it->on = true;
            id = it->id;
        } else {
            Source s;
            s.id = id = set_.newId();
            s.kind = kind;
            s.what = primary;
            s.name = what == 0 ? L"Cualquier juego" : L"Pantalla completa";
            set_.sources.push_back(s);
        }
        toFront(id);
        changed();
    }
    go(Studio);
    if (what == 2) chooseProgram(false);
    dirty();
}

void Gallery::checkUpdate(bool manual) {
    auto u = update_;
    int s = u->state;
    if (s == UpdateState::Checking || s == UpdateState::Installing) return;
    u->manual = manual;
    u->state = UpdateState::Checking;
    HWND w = wnd_;
    std::thread([u, w] {
        Release r = latestRelease();
        u->release = r;
        u->error = r.error;
        bool newer = r.ok && !r.url.empty() && isNewer(r.version, VERSION_TEXT_W);
        u->state = newer ? UpdateState::Available : r.ok && (r.error.empty() || !isNewer(r.version, VERSION_TEXT_W)) ? UpdateState::Latest : UpdateState::Failed;
        logLine("update check: %s %s", narrow(r.version).c_str(), r.error.c_str());
        PostMessageW(w, GM_UPDATE, 0, 0);
    }).detach();
    dirty();
}

void Gallery::startUpdate() {
    auto u = update_;
    if (u->state != UpdateState::Available && u->state != UpdateState::InstallFailed) return;
    u->state = UpdateState::Installing;
    u->progress = 0;
    HWND w = wnd_;
    std::thread([u, w] {
        std::string e = installUpdate(u->release, &u->progress);
        if (!e.empty()) {
            u->error = e;
            u->state = UpdateState::InstallFailed;
        }
        PostMessageW(w, GM_UPDATE, 1, 0);
    }).detach();
    toast(L"Descargando la versión " + u->release.version + L"...", nullptr, L"", L"Cuando termine, Killcam se cierra y se abre sola.");
    dirty();
}

void Gallery::step(int by) {
    if (!clip_) return;
    View was = view_;
    view_ = backView_;  // the list the clip was opened from
    auto l = shown();
    view_ = was;
    auto it = std::find(l.begin(), l.end(), clip_);
    if (it == l.end()) return;
    long k = (it - l.begin()) + by;
    if (k < 0 || k >= (long)l.size()) return;
    openClip(l[k]);
}

void Gallery::startMicTest(int id) {
    Source* s = set_.find(id);
    if (!s || s->kind != Source::Mic) return;
    if (mic_ && (mic_->phase == MicTest::Listening || mic_->phase == MicTest::Playing || mic_->phase == MicTest::Idle)) return;
    mic_ = std::make_shared<MicTest>();
    micFor_ = id;
    micAt_ = now100();
    std::thread([m = mic_, what = s->what] { testMic(what, m.get()); }).detach();
    dirty();
}

// ------------------------------------------------------------ input

bool Gallery::key(WPARAM k, bool) {
    if (intro_ >= 0) {
        intro_ = std::max(intro_, 2.62f);
        return true;
    }
    if (binding_) {
        if (k == VK_CONTROL || k == VK_SHIFT || k == VK_MENU || k == VK_LWIN || k == VK_RWIN) return true;
        binding_ = false;
        if (k != VK_ESCAPE) {
            set_.mods = (GetKeyState(VK_CONTROL) < 0 ? MOD_CONTROL : 0) | (GetKeyState(VK_MENU) < 0 ? MOD_ALT : 0) | (GetKeyState(VK_SHIFT) < 0 ? MOD_SHIFT : 0);
            set_.key = (UINT)k;
        }
        changed();
        return true;
    }
    if (!menu_.empty()) {
        int n = (int)menu_.size();
        if (k == VK_ESCAPE) menu_.clear();
        else if (k == VK_DOWN || k == VK_UP) do menuSel_ = (menuSel_ < 0 ? (k == VK_DOWN ? 0 : n - 1) : (menuSel_ + (k == VK_DOWN ? 1 : n - 1)) % n); while (!menu_[menuSel_].act);
        else if (k == VK_RETURN && menuSel_ >= 0) {
            auto f = menu_[menuSel_].act;
            menu_.clear();
            f();
        }
        dirty();
        return true;
    }
    if (welcome_ >= 0) {
        if (k == VK_ESCAPE) finishWelcome();
        else if (k == VK_RETURN) {
            if (welcome_ < 2) welcome_++;
            else finishWelcome();
        }
        dirty();
        return true;
    }
    if (sheet_ != NoSheet) {
        if (k == VK_ESCAPE) closeSheet();
        return true;
    }
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (ctrl && k >= '1' && k <= '4') {
        static const View to[] = {Studio, All, Blur, Config};
        if (view_ != to[k - '1'] || view_ == Clip) go(to[k - '1']);
        return true;
    }
    if (k == VK_F1) {
        go(Config);
        scrollToEnd_ = true;
        return true;
    }
    if (view_ == Studio) {
        Source* s = chosen_ ? set_.find(chosen_) : nullptr;
        if (k == VK_DELETE && s) removeSource(chosen_);
        else if (k == VK_ESCAPE) chosen_ = 0;
        else if (s && s->isLayer() && k >= VK_LEFT && k <= VK_DOWN) {
            float by = GetKeyState(VK_SHIFT) < 0 ? .02f : .002f;
            (k == VK_LEFT || k == VK_RIGHT ? s->x : s->y) += (k == VK_LEFT || k == VK_UP ? -by : by);
            changed();
        } else return false;
        dirty();
        return true;
    }
    if (ctrl && k == 'F' && clipsView()) {
        ShowWindow(search_, SW_SHOWNA);
        SetFocus(search_);
        return true;
    }
    if (clipsView()) {  // what is picked, or everything
        auto sel = selection();
        if (ctrl && k == 'A') {
            for (auto& i : shown()) selected_.insert(i->f.path);
            dirty();
            return true;
        }
        if (k == VK_ESCAPE && !selected_.empty()) {
            selected_.clear();
            dirty();
            return true;
        }
        if (!sel.empty()) {
            if (k == VK_DELETE) return removeClips(sel), true;
            if (k == 'F' && !ctrl) return favorite(sel), true;
            if (k == 'C' && ctrl) {
                std::vector<std::wstring> p;
                for (auto& i : sel) p.push_back(i->f.path);
                toast(copyFilesToClipboard(wnd_, p) ? L"Copiados. Pegalos en Discord o en una carpeta con Ctrl + V." : L"No pude copiarlos");
                return true;
            }
            if (k == 'B' && !ctrl) {
                for (auto& i : sel) enqueueBlur(i, true);
                toast(std::to_wstring(sel.size()) + L" a la cola del blur");
                return true;
            }
            if (k == VK_RETURN && sel.size() == 1) return openClip(sel[0]), true;
        }
    }
    if (view_ != Clip) {
        float page = c_.height() - 120;
        float by = k == VK_DOWN ? 80 : k == VK_UP ? -80 : k == VK_NEXT ? page : k == VK_PRIOR ? -page : k == VK_HOME ? -1e9f : k == VK_END ? 1e9f : 0;
        if (by) scrollTo_ = std::clamp(scrollTo_ + by, 0.f, scrollMax_);
        if (k == VK_ESCAPE && !query_.empty()) SetWindowTextW(search_, L"");
        dirty();
        return by != 0;
    }
    switch (k) {
        case VK_ESCAPE: case VK_BACK: closeClip(); return true;
        case VK_SPACE:
            if (!player_.playing() && player_.position() >= b_ - .05) player_.seek(a_);
            player_.play(!player_.playing());
            dirty();
            return true;
        case VK_LEFT: case VK_RIGHT: player_.seek(std::clamp(player_.position() + (k == VK_LEFT ? -1 : 1) * (shift ? 5 : 1), a_, std::max(a_, b_ - .05))); dirty(); return true;
        case VK_UP: case VK_DOWN: step(k == VK_UP ? -1 : 1); return true;
        case VK_DELETE: removeClip(clip_); return true;
        case 'C': if (ctrl) copy(clip_); return ctrl;
        case 'F': if (!ctrl) favorite({clip_}); return !ctrl;
        case 'B': if (!ctrl) openBlur(clip_); return !ctrl;
    }
    return false;
}

LRESULT CALLBACK Gallery::editProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        if (w == gSelf->field_) {
            PostMessageW(gSelf->wnd_, WM_EDITED, 1, wp == VK_RETURN);
            return 0;
        }
        if (w == gSelf->name_ && wp == VK_ESCAPE && gSelf->clip_) SetWindowTextW(w, gSelf->clip_->f.title.c_str());
        if (w == gSelf->search_ && wp == VK_ESCAPE) SetWindowTextW(w, L"");
        SetFocus(gSelf->wnd_);
        return 0;
    }
    if (m == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;  // no beep
    if (m == WM_KILLFOCUS && w == gSelf->name_) PostMessageW(gSelf->wnd_, WM_EDITED, 0, 0);
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) gSelf->dirty();
    return DefSubclassProc(w, m, wp, lp);
}

LRESULT Gallery::frameHit(LPARAM lp) {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    LRESULT d = DefWindowProcW(wnd_, WM_NCHITTEST, 0, lp);
    if (d == HTLEFT || d == HTRIGHT || d == HTBOTTOM || d == HTBOTTOMLEFT || d == HTBOTTOMRIGHT) return d;
    ScreenToClient(wnd_, &p);
    float x = p.x / c_.scale(), y = p.y / c_.scale(), w = c_.width();
    if (!IsZoomed(wnd_) && y < 5) return x < 8 ? HTTOPLEFT : x > w - 8 ? HTTOPRIGHT : HTTOP;
    if (y >= kBar) return HTCLIENT;
    if (x >= w - 57) return HTCLOSE;
    if (x >= w - 99) return HTMAXBUTTON;
    if (x >= w - 141) return HTMINBUTTON;
    if (modal()) return HTCLIENT;
    for (auto& h : hits_) if (h.b.has(x, y)) return HTCLIENT;
    return HTCAPTION;
}

LRESULT Gallery::proc(UINT m, WPARAM wp, LPARAM lp) {
    float s = c_.scale();
    switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_NCCALCSIZE:
            if (wp) {  // our own bar replaces the title bar; borders, shadow and snapping stay
                RECT& c = ((NCCALCSIZE_PARAMS*)lp)->rgrc[0];
                LONG top = c.top;
                DefWindowProcW(wnd_, m, wp, lp);
                c.top = top + (IsZoomed(wnd_) ? GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER) : 0);
                return 0;
            }
            break;
        case WM_NCHITTEST: return frameHit(lp);
        case WM_NCMOUSEMOVE: {
            int k = wp == HTMINBUTTON ? 1 : wp == HTMAXBUTTON ? 2 : wp == HTCLOSE ? 3 : 0;
            if (k != frameHot_) frameHot_ = k, dirty();
            mx_ = my_ = -1;
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE | TME_NONCLIENT, wnd_, 0};
            TrackMouseEvent(&t);
            break;
        }
        case WM_NCMOUSELEAVE:
            frameHot_ = 0;
            dirty();
            break;
        case WM_NCLBUTTONDOWN:
            if (intro_ >= 0) intro_ = std::max(intro_, 2.62f);
            if (wp == HTMINBUTTON || wp == HTMAXBUTTON || wp == HTCLOSE) return 0;
            break;
        case WM_NCLBUTTONUP:
            if (wp == HTMINBUTTON) ShowWindow(wnd_, SW_MINIMIZE);
            else if (wp == HTMAXBUTTON) ShowWindow(wnd_, IsZoomed(wnd_) ? SW_RESTORE : SW_MAXIMIZE);
            else if (wp == HTCLOSE) PostMessageW(wnd_, WM_CLOSE, 0, 0);
            else break;
            frameHot_ = 0;
            return 0;
        case WM_PAINT: ValidateRect(wnd_, nullptr); paint(); return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                c_.resize();
                paint();
            } else if (player_.isOpen()) player_.play(false);
            return 0;
        case WM_DPICHANGED: {
            auto* r = (RECT*)lp;
            SetWindowPos(wnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            c_.resize();
            DeleteObject(fSearch_);
            DeleteObject(fName_);
            SendMessageW(search_, WM_SETFONT, (WPARAM)(fSearch_ = c_.gdiFont(14, 400)), TRUE);
            SendMessageW(name_, WM_SETFONT, (WPARAM)(fName_ = c_.gdiFont(22, 700)), TRUE);
            DeleteObject(fField_);
            SendMessageW(field_, WM_SETFONT, (WPARAM)(fField_ = c_.gdiFont(15, 400)), TRUE);
            dirty();
            return 0;
        }
        case WM_GETMINMAXINFO: ((MINMAXINFO*)lp)->ptMinTrackSize = {(LONG)(960 * s), (LONG)(660 * s)}; return 0;
        case WM_MOUSEMOVE: {
            mx_ = GET_X_LPARAM(lp) / s;
            my_ = GET_Y_LPARAM(lp) / s;
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, wnd_, 0};
            TrackMouseEvent(&t);
            if (drag_) drag_(mx_, my_, 1);
            else if (!downFile_.empty() && (wp & MK_LBUTTON) && std::hypot(mx_ - downX_, my_ - downY_) > 8) {
                std::wstring f = downFile_;
                downFile_.clear();
                downClick_ = nullptr;
                pressed_ = 0;
                ReleaseCapture();
                dragOut(wnd_, f);
            }
            dirty();
            return 0;
        }
        case WM_MOUSELEAVE:
            if (!drag_) mx_ = my_ = -1;
            dirty();
            return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
            mx_ = GET_X_LPARAM(lp) / s;
            my_ = GET_Y_LPARAM(lp) / s;
            if (intro_ >= 0) {
                intro_ = std::max(intro_, 2.62f);
                return 0;
            }
            SetFocus(wnd_);
            if (binding_) key(VK_ESCAPE, false);
            SetCapture(wnd_);
            downX_ = mx_;
            downY_ = my_;
            pressed_ = 0;
            for (size_t i = hits_.size(); i--;) if (hits_[i].b.has(mx_, my_)) {
                Hit h = hits_[i];
                pressed_ = hover_ = h.id;
                downClick_ = h.click;
                downFile_ = h.file;
                drag_ = h.drag;
                if (drag_) {
                    auto d = drag_;
                    d(mx_, my_, 0);
                }
                break;
            }
            dirty();
            return 0;
        }
        case WM_LBUTTONUP: {
            ReleaseCapture();
            if (drag_) {
                auto d = drag_;
                drag_ = nullptr;
                d(mx_, my_, 2);
            }
            auto f = downClick_;
            int id = pressed_;
            downClick_ = nullptr;
            downFile_.clear();
            pressed_ = 0;
            dirty();
            if (f) for (size_t i = hits_.size(); i--;) if (hits_[i].b.has(mx_, my_)) {
                if (hits_[i].id == id) f();
                break;
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            if ((HWND)lp != wnd_ && drag_) {
                auto d = drag_;
                drag_ = nullptr;
                d(mx_, my_, 2);
            }
            return 0;
        case WM_RBUTTONUP:
            if (intro_ >= 0) return 0;
            if (!menu_.empty()) {  // a right click somewhere else moves the menu there
                menu_.clear();
                paint();
            }
            mx_ = GET_X_LPARAM(lp) / s;
            my_ = GET_Y_LPARAM(lp) / s;
            for (size_t i = hits_.size(); i--;) if (hits_[i].b.has(GET_X_LPARAM(lp) / s, GET_Y_LPARAM(lp) / s)) {
                auto f = hits_[i].menu;
                if (f) f();
                break;
            }
            return 0;
        case WM_XBUTTONUP:
            if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) closeClip();
            return TRUE;
        case WM_MOUSEWHEEL:
            if (menu_.empty() && sheet_ != NoSheet) {
                sheetScroll_ = std::clamp(sheetScroll_ - GET_WHEEL_DELTA_WPARAM(wp) / 120.f * 90, 0.f, sheetMax_);
                dirty();
                return 0;
            }
            for (size_t i = hits_.size(); i--;) if (hits_[i].b.has(mx_, my_)) {
                if (hits_[i].wheel) {
                    auto f = hits_[i].wheel;
                    f(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1);
                    return 0;
                }
                break;
            }
            if (view_ != Clip && !modal()) scrollTo_ = std::clamp(scrollTo_ - GET_WHEEL_DELTA_WPARAM(wp) / 120.f * 110, 0.f, scrollMax_);
            dirty();
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                LPCWSTR cur = (LPCWSTR)IDC_ARROW;
                for (auto& h : hits_) if (h.id == hover_) cur = h.cursor;
                SetCursor(LoadCursorW(nullptr, cur));
                return TRUE;
            }
            break;
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
            if (key(wp, m == WM_SYSKEYDOWN)) return 0;
            break;
        case WM_COMMAND:
            if ((HWND)lp == search_ && HIWORD(wp) == EN_CHANGE) {
                wchar_t b[200];
                GetWindowTextW(search_, b, 200);
                query_ = b;
                scroll_ = scrollTo_ = 0;
                dirty();
            }
            return 0;
        case WM_CTLCOLOREDIT: {
            HDC d = (HDC)wp;
            bool search = (HWND)lp == search_, edit = (HWND)lp == field_ || (!search && GetFocus() == name_);
            uint32_t bg = search ? cPanel : edit ? cRaised : cBg;
            SetTextColor(d, RGB(0xF2, 0xF2, 0xF2));
            SetBkColor(d, RGB(bg >> 16, bg >> 8 & 255, bg & 255));
            return (LRESULT)(search ? bPanel_ : edit ? bRaised_ : bWin_);
        }
        case WM_EDITED: {
            if (wp) {  // the question panel
                wchar_t t[200];
                GetWindowTextW(field_, t, 200);
                auto f = askThen_;
                closeSheet();
                if (lp && f && t[0]) f(t);
                return 0;
            }
            wchar_t b[260];
            GetWindowTextW(name_, b, 260);
            renameClip(b);
            InvalidateRect(name_, nullptr, TRUE);
            return 0;
        }
        case WM_WORK: finished((Done*)lp); return 0;
        case WM_COPYDATA: {  // a message from the recorder, shown here instead of next to the clock
            auto* d = (COPYDATASTRUCT*)lp;
            if (d->dwData != kNoticeData || d->cbData < 2 || intro_ >= 0) return FALSE;
            std::wstring t((const wchar_t*)d->lpData, d->cbData / 2);
            while (!t.empty() && !t.back()) t.pop_back();
            size_t nl = t.find(L'\n');
            toast(t.substr(0, nl), nullptr, L"Deshacer", nl == std::wstring::npos ? L"" : t.substr(nl + 1));
            return TRUE;
        }
        case GM_UPDATE: {
            auto& u = *update_;
            if (!wp) {
                FILETIME f;
                GetSystemTimeAsFileTime(&f);
                prefs_.checked = (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime;
                prefs_.save();
                if (u.state == UpdateState::Available) toast(L"Hay una versión nueva de Killcam: " + u.release.version, [this] { toastUntil_ = 0; undo_ = nullptr; startUpdate(); }, L"Actualizar");
                else if (u.manual && u.state == UpdateState::Latest) toast(L"Tenés la última versión");
                else if (u.manual) toast(L"No pude fijarme si hay versión nueva", nullptr, L"", widen(u.error));
            } else if (u.state == UpdateState::InstallFailed) toast(L"No se pudo actualizar", nullptr, L"", widen(u.error));
            dirty();
            return 0;
        }
        case WM_TIMER: {
            wchar_t b[128] = L"El grabador está cerrado";
            HWND r = FindWindowW(kRecorderClass, nullptr);
            if (r) GetWindowTextW(r, b, 128);
            if (r && !live_) live_ = openLive();
            if (!r && live_) {
                closeLive(live_);
                live_ = nullptr;
                shotSeen_ = -1;
            }
            if (view_ == Studio && !IsIconic(wnd_)) {
                covered_ = covered();
                static int turn = 0;
                if (!(turn++ & 1)) {
                    std::set<std::wstring> open;
                    for (auto& a : openWindows()) open.insert(a.exe);
                    if (open != openNow_) openNow_ = open, dirty();
                    std::set<std::wstring> screens;
                    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT, LPARAM p) -> BOOL {
                        MONITORINFOEXW i{};
                        i.cbSize = sizeof i;
                        if (GetMonitorInfoW(h, &i)) ((std::set<std::wstring>*)p)->insert(i.szDevice);
                        return TRUE;
                    }, (LPARAM)&screens);
                    if (screens != screensNow_) screensNow_ = screens, dirty();
                    for (auto& s : set_.sources) if (s.isSound()) {
                        std::wstring n = soundLabel(s);
                        if (soundLabels_[s.id] != n) soundLabels_[s.id] = n, dirty();
                    }
                }
            }
            if (unsaved_ && !drag_) unsaved_ = false, changed();
            static int jobTurn = 0;
            bool working = std::any_of(jobs_.begin(), jobs_.end(), [](const BlurJob& j) { return j.state == L"trabajando" || j.state == L"espera"; });
            if (working || (view_ == Blur && !(jobTurn++ & 1))) refreshJobs();  // twice a second while one is running
            if (live_ && live_->state == Live::Hidden) swprintf(b, 128, L"%ls tapado", live_->name);
            if (status_ != b) {
                status_ = b;
                dirty();
            }
            if (view_ == Config && !IsIconic(wnd_)) {
                static int perfTurn = 0;
                if (!(perfTurn++ & 1)) usageNow_ = usage_.sample();
                dirty();
            }
            if (mic_ && (mic_->phase == MicTest::Done || mic_->phase == MicTest::Failed)) {
                if (mic_->phase == MicTest::Done) toast(L"¿Te escuchaste bien?", nullptr, L"", L"Si sonó bajo, subí su línea. Si no se escuchó nada, elegí otro micrófono con clic derecho.");
                else toast(L"No pude probar ese micrófono", nullptr, L"", L"Fijate que esté conectado y que Windows le dé permiso a las aplicaciones.");
                mic_.reset();
                micFor_ = 0;
                dirty();
            }
            if (toastUntil_ && now100() > toastUntil_) {
                toastUntil_ = 0;
                undo_ = nullptr;
                flushRemoved();
                dirty();
            }
            return 0;
        }
        case WM_ACTIVATE:
            efficient(LOWORD(wp) == WA_INACTIVE);  // in the background it does not need fast cores
            if (LOWORD(wp) != WA_INACTIVE) {
                rescanAt_ = now100();  // in case something changed while we were not looking
                if (!drag_ && !unsaved_ && !binding_) set_.load();
                covered_ = false;
            }
            break;
        case GM_SAVED:
            rescanAt_ = now100();
            if (view_ == Studio) {
                flash_ = now100();
                toast(L"Clip guardado", [this] {
                    toastUntil_ = 0;
                    undo_ = nullptr;
                    rescan();
                    if (!items_.empty()) openClip(items_.front());
                }, L"Ver");
            }
            return 0;
        case GM_BLUR:
            if (wp) loadPreview(lp != 0);
            else refreshJobs();
            return 0;
        case WM_SHOT: {
            std::unique_ptr<Shot> p((Shot*)lp);
            if (p->serial == choicesSerial_ && wp && sheet_ == Screens) {
                size_t k = (size_t)(intptr_t)p->window - 1;
                if (k < screens_.size()) screens_[k].shot = c_.bitmap(p->pic);
            } else if (p->serial == choicesSerial_) for (auto& c : choices_) if (c.window == p->window) c.shot = c_.bitmap(p->pic);
            dirty();
            return 0;
        }
        case WM_DROPFILES: {
            wchar_t f[1024];
            if (DragQueryFileW((HDROP)wp, 0, f, 1024)) {
                if (view_ != Studio) go(Studio);
                chooseImage(f);
            }
            DragFinish((HDROP)wp);
            return 0;
        }
        case GM_GAME:
            // While you play there should be nothing but the recorder. Unfinished work is completed first.
            if (!busy_ && !modal()) PostMessageW(wnd_, WM_CLOSE, 0, 0);
            return 0;
        case WM_CLOSE: {
            WINDOWPLACEMENT p{};
            p.length = sizeof p;
            if (GetWindowPlacement(wnd_, &p)) {
                RECT& r = p.rcNormalPosition;
                set_.load();
                set_.window = std::to_wstring(r.left) + L"," + std::to_wstring(r.top) + L"," + std::to_wstring(r.right) + L"," + std::to_wstring(r.bottom) + L"," + (p.showCmd == SW_SHOWMAXIMIZED ? L"1" : L"0");
                FILETIME f;
                GetSystemTimeAsFileTime(&f);
                set_.lastVisit = (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime;
                set_.save();
            }
            if (live_) live_->wanted = 0;
            if (mic_) mic_->stop = true;
            if (binding_) key(VK_ESCAPE, false);
            closeSheet();
            shotsStop_ = true;
            if (shots_.joinable()) shots_.join();
            ShowWindow(wnd_, SW_HIDE);
            player_.close();
            flushRemoved();
            work_.stop();
            DestroyWindow(wnd_);
            return 0;
        }
        case WM_DESTROY:
            quit_ = true;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(wnd_, m, wp, lp);
}

LRESULT CALLBACK Gallery::wndProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (!gSelf || !gSelf->wnd_) return DefWindowProcW(w, m, wp, lp);
    return gSelf->proc(m, wp, lp);
}

int Gallery::run(HINSTANCE inst, bool intro) {
    BOOL motion = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &motion, 0);
    if (intro && motion) intro_ = 0;
    gSelf = this;
    inst_ = inst;
    OleInitialize(nullptr);
    set_.load();
    prefs_.load();
    welcome_ = prefs_.welcomed ? -1 : 0;
    root_ = clipsFolder();
    boot_ = startsWithWindows();

    WNDCLASSEXW k{};
    k.cbSize = sizeof k;
    k.style = CS_DBLCLKS;
    k.lpfnWndProc = wndProc;
    k.hInstance = inst;
    k.lpszClassName = kGalleryClass;
    k.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CXICON), 0);
    k.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CXSMICON), 0);
    k.hbrBackground = bWin_ = CreateSolidBrush(RGB(cBg >> 16, cBg >> 8 & 255, cBg & 255));
    bPanel_ = CreateSolidBrush(RGB(cPanel >> 16, cPanel >> 8 & 255, cPanel & 255));
    bRaised_ = CreateSolidBrush(RGB(cRaised >> 16, cRaised >> 8 & 255, cRaised & 255));
    RegisterClassExW(&k);

    HDC sd = GetDC(nullptr);
    float sc = GetDeviceCaps(sd, LOGPIXELSX) / 96.f;
    ReleaseDC(nullptr, sd);
    RECT area;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    int W = std::min<int>((int)(1260 * sc), area.right - area.left - 40), H = std::min<int>((int)(800 * sc), area.bottom - area.top - 40);
    RECT r{area.left + (area.right - area.left - W) / 2, area.top + (area.bottom - area.top - H) / 2, 0, 0};
    r.right = r.left + W;
    r.bottom = r.top + H;
    int l, t, ri, bo, mx = 0;
    if (swscanf(set_.window.c_str(), L"%d,%d,%d,%d,%d", &l, &t, &ri, &bo, &mx) == 5) {
        RECT old{l, t, ri, bo};
        if (MonitorFromRect(&old, MONITOR_DEFAULTTONULL) && ri - l > 300 && bo - t > 200) r = old;
    }
    HWND w = CreateWindowExW(0, kGalleryClass, L"Killcam", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    BOOL dark = TRUE;
    COLORREF cap = RGB(cLine2 >> 16, cLine2 >> 8 & 255, cLine2 & 255);
    DwmSetWindowAttribute(w, 20, &dark, sizeof dark);   // dark title bar
    DwmSetWindowAttribute(w, 34, &cap, sizeof cap);     // thin grey border, on Windows 11
    if (!c_.init(w)) {
        MessageBoxW(nullptr, L"No pude abrir la ventana: la placa de video no respondió. Tus clips están en la carpeta Videos\\Killcam.", L"Killcam", MB_ICONERROR);
        return 1;
    }
    for (HWND* e : {&search_, &name_, &field_}) {
        *e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, w, nullptr, inst, nullptr);
        SetWindowSubclass(*e, editProc, 1, 0);
    }
    SendMessageW(search_, EM_SETCUEBANNER, TRUE, (LPARAM)L"Buscar un clip");
    SendMessageW(name_, EM_SETLIMITTEXT, 80, 0);
    SendMessageW(search_, WM_SETFONT, (WPARAM)(fSearch_ = c_.gdiFont(14, 400)), FALSE);
    SendMessageW(name_, WM_SETFONT, (WPARAM)(fName_ = c_.gdiFont(22, 700)), FALSE);
    SendMessageW(field_, EM_SETLIMITTEXT, 60, 0);
    SendMessageW(field_, WM_SETFONT, (WPARAM)(fField_ = c_.gdiFont(15, 400)), FALSE);
    DragAcceptFiles(w, TRUE);
    wnd_ = w;
    SetWindowPos(w, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);  // apply our own frame
    c_.resize();
    work_.start(w);
    rescan();
    live_ = openLive();
    loadLayers();
    proc(WM_TIMER, 0, 0);
    if (HWND r = FindWindowW(kRecorderClass, nullptr)) look(), PostMessageW(r, RM_LOOK, 0, 0);
    SetTimer(w, 1, 500, nullptr);
    watch_ = FindFirstChangeNotificationW(root_.c_str(), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE);
    last_ = entered_ = now100();
    ShowWindow(w, mx ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    SetForegroundWindow(w);
    welcomeAt_ = now100();
    {
        FILETIME f;
        GetSystemTimeAsFileTime(&f);
        uint64_t now = (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime;
        if (prefs_.autoUpdate && now - prefs_.checked > 12ull * 3600 * 10000000) checkUpdate(false);
    }

    while (!quit_) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) quit_ = true;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (quit_) break;
        if ((dirty_ || moving_) && !IsIconic(wnd_)) paint();
        // The studio shows something new about thirty times per second, and nothing at all when it cannot be seen.
        bool alive = live() && !covered_ && !IsIconic(wnd_) && intro_ < 0;
        bool still = !(dirty_ || moving_) || IsIconic(wnd_);
        DWORD n = watch_ != INVALID_HANDLE_VALUE ? 1 : 0;
        DWORD wait = MsgWaitForMultipleObjectsEx(n, &watch_, still ? (alive ? 30 : rescanAt_ ? 100 : INFINITE) : 0, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (alive && wait == WAIT_TIMEOUT) dirty_ = true;
        if (n && wait == WAIT_OBJECT_0) {
            FindNextChangeNotification(watch_);
            rescanAt_ = now100() + kSecond * 3 / 10;  // a file being written makes many changes: wait for it to settle
        }
        if (rescanAt_ && now100() > rescanAt_) {
            rescanAt_ = 0;
            rescan();
        }
    }
    if (watch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(watch_);
    OleUninitialize();
    return 0;
}

}  // namespace ui

int runGallery(HINSTANCE inst, bool intro) {
    if (HWND w = FindWindowW(kGalleryClass, nullptr)) {
        if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
        SetForegroundWindow(w);
        return 0;
    }
    auto g = std::make_unique<ui::Gallery>();
    return g->run(inst, intro);
}
