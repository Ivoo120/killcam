// The Blur page: pick a clip, see it before and after, and send it to the queue.
#include "ui.h"

namespace ui {

const BlurJob* Gallery::jobFor(const std::wstring& path) {
    for (auto it = jobs_.rbegin(); it != jobs_.rend(); ++it)
        if (it->in == path && (it->state == L"trabajando" || it->state == L"espera")) return &*it;
    return nullptr;
}

void Gallery::working(Box pic, const BlurJob& j, float size, int id) {
    bool queued = j.state != L"trabajando";
    float t = (float)((now100() % (24 * kSecond / 10)) / 24e6), shown = anim(id, queued ? 0 : j.progress / 10.f, 3);
    float pulse = .5f - .5f * std::cos(t * 2 * 6.2831853f);  // the quarter goes in and comes back out, twice a turn
    c_.fill(pic, cBg, std::min(pic.w, pic.h) > 200 ? 20 : 16, .72f);
    float cy = pic.y + pic.h / 2 - size * (queued ? .25f : .38f), label = std::max(13.f, size * .42f);
    c_.mark(pic.x + pic.w / 2 - size / 2, cy - size / 2, size, 1, 1, t, pulse);
    std::wstring text = queued ? L"En cola" : std::to_wstring((int)std::floor(shown)) + L"%";
    c_.text(text, {pic.x, cy + size * .62f, pic.w, label * 1.5f}, {label, 600, cInk, 1, false, -.01f});
    moving_ = true;
}

ItemPtr Gallery::blurItem() {
    if (!blurPath_.empty())
        if (auto i = find(blurPath_)) return i;
    return nullptr;
}

void Gallery::openBlur(ItemPtr i) {
    if (view_ != Blur) go(Blur);
    if (!i) return;
    if (!i->ready) {
        i->info = readInfo(i->f.path);
        i->ready = i->info.ok;
    }
    blurPath_ = i->f.path;
    // People press the key right after something happens: the good part is near the end.
    blurAt_ = i->ready ? std::max(0.0, i->info.duration - 3.5) : 0;
    before_.Reset();
    after_.Reset();
    shownKey_.clear();
    wantPreview();
}

// The preview follows the settings, a moment after they stop changing.
void Gallery::wantPreview() {
    previewDue_ = now100() + kSecond * 35 / 100;
    dirty();
}

void Gallery::askPreview() {
    auto i = blurItem();
    if (!i || !i->ready || previewBusy_) return;
    std::wstring key = i->f.path + L"|" + std::to_wstring(set_.blurFps) + L"|" + std::to_wstring(set_.blurAmount) + L"|" + std::to_wstring(set_.blurInterpolate) + L"|" + std::to_wstring(std::lround(blurAt_ * 100));
    if (key == shownKey_ || key == askedKey_) return;
    BlurJob j;
    j.file = blurFolder() + L"\\vista.ini";
    DeleteFileW(j.file.c_str());
    j.in = i->f.path;
    j.fps = set_.blurFps;
    j.amount = set_.blurAmount;
    j.interpolate = set_.blurInterpolate;
    j.at = blurAt_;
    j.save();
    if (!startBlur(j, true)) {
        previewFailed_ = true;
        return;
    }
    askedKey_ = key;
    previewBusy_ = true;
    previewSince_ = now100();
}

void Gallery::loadPreview(bool ok) {
    std::wstring key = askedKey_;
    previewBusy_ = false;
    askedKey_.clear();
    previewFailed_ = !ok;
    if (ok)
        if (FILE* f = _wfopen(previewFile().c_str(), L"rb")) {
            int32_t d[2] = {};
            Picture a, b;
            if (fread(d, 4, 2, f) == 2 && d[0] > 0 && d[1] > 0 && d[0] <= 8192 && d[1] <= 8192) {
                a.width = b.width = d[0];
                a.height = b.height = d[1];
                a.bgra.resize((size_t)d[0] * d[1]);
                b.bgra.resize(a.bgra.size());
                if (fread(a.bgra.data(), 4, a.bgra.size(), f) == a.bgra.size() && fread(b.bgra.data(), 4, b.bgra.size(), f) == b.bgra.size()) {
                    after_ = c_.bitmap(a);
                    before_ = c_.bitmap(b);
                    previewAspect_ = (float)d[0] / d[1];
                    shownKey_ = key;
                }
            }
            fclose(f);
        }
    dirty();
}

void Gallery::refreshJobs() {
    auto jobs = blurJobs();
    for (auto& j : jobs) {
        if (j.state == L"trabajando" && !alive(j)) {  // its process is gone without saying why
            j.state = L"error";
            j.error = L"Se cortó antes de terminar.";
            j.set(L"estado", j.state);
            j.set(L"error", j.error);
        }
        // A job that just finished, seen for the first time by this window.
        bool fresh = !doneSeen_.count(j.file) && std::any_of(jobs_.begin(), jobs_.end(), [&](const BlurJob& o) { return o.file == j.file && o.state != j.state; });
        if ((j.state == L"listo" || j.state == L"error") && fresh) {
            if (j.state == L"listo") {
                std::wstring out = j.out;
                rescan();
                toast(L"Blur listo: reemplazó al original", [this, out] {
                    toastUntil_ = 0;
                    undo_ = nullptr;
                    rescan();
                    if (auto i = find(out)) openClip(i);
                }, L"Ver");
            } else toast(L"El blur falló: " + j.error);
        }
        if (j.state == L"listo" || j.state == L"error") doneSeen_.insert(j.file);
    }
    jobs_ = jobs;
    dirty();
}

void Gallery::enqueueBlur(ItemPtr which, bool quiet) {
    auto i = which ? which : blurItem();
    if (!i || jobFor(i->f.path)) return;
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    BlurJob j;
    static uint64_t last = 0;  // several in the same instant still get different files
    j.made = std::max<uint64_t>((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime, last + 1);
    last = j.made;
    j.file = blurFolder() + L"\\" + std::to_wstring(j.made) + L".ini";
    j.in = i->f.path;
    j.fps = set_.blurFps;
    j.amount = set_.blurAmount;
    j.interpolate = set_.blurInterpolate;
    j.replace = true;
    j.state = L"espera";
    j.save();
    bool busy = std::any_of(jobs_.begin(), jobs_.end(), [](const BlurJob& o) { return o.state == L"trabajando" && alive(o); });
    nextBlur();
    refreshJobs();
    if (!quiet) toast(busy ? L"En la cola. Empieza cuando termine el anterior." : L"Blureando. Podés cerrar la ventana: sigue solo.", nullptr, L"", L"Cuando termine, el clip con blur reemplaza al original.");
}

// ------------------------------------------------------------ drawing

void Gallery::blurPage(Box b) {
    const float m = 16, gap = 14, side = std::clamp(b.w * .27f, 300.f, 360.f);
    Box in{b.x + m, b.y + 2, b.w - m * 2, b.h - 2 - m};
    if (!blurItem() && !items_.empty() && blurPath_.empty()) {
        // The newest clip at 120 fps, or simply the newest.
        ItemPtr pick = items_.front();
        for (auto& it : items_) if (it->ready && it->info.fps > 90) { pick = it; break; }
        openBlur(pick);
    }
    if (previewDue_ && now100() > previewDue_ && !previewBusy_) {
        previewDue_ = 0;
        askPreview();
    }
    if (previewBusy_ && now100() - previewSince_ > 90 * kSecond) previewBusy_ = false, askedKey_.clear();  // it will not answer
    bool custom = !set_.blurInterpolate || (set_.blurAmount != 50 && set_.blurAmount != 100 && set_.blurAmount != 200);
    float need = blurManual_ || custom ? 600 : 490;  // the hand-made settings take more room from the queue
    float left = in.w - side - gap, low = std::max(120.f, in.h - need - gap);
    arrive(0);
    blurPicture({in.x, in.y, left, in.h});
    arrive(2);
    blurOptions({in.x + left + gap, in.y, side, in.h - low - gap});
    arrive(3);
    blurQueue({in.x + left + gap, in.y + in.h - low, side, low});
    settle();
    scrollMax_ = 0;
}

void Gallery::blurPicture(Box b) {
    c_.fill(b, cPanel, 22);
    auto it = blurItem();
    if (!it) {
        c_.text(items_.empty() ? L"Todavía no hay clips para blurear" : L"Elegí un clip", {b.x, b.y + b.h / 2 - 40, b.w, 34}, {21, 600, cInk, 1, false, -.02f, true});
        c_.text(L"Grabá algo con F8 y volvé.", {b.x, b.y + b.h / 2 - 4, b.w, 24}, {14.5f, 400, cMute, 1});
        if (!items_.empty()) {
            float bw = c_.measure(L"Elegir clip", {13.5f, 600}) + 34;
            button(std::round(b.x + (b.w - bw) / 2), b.y + b.h / 2 + 30, L"Elegir clip", -1, idOf(150), [this] { sheet_ = ClipPick; sheetAt_ = now100(); sheetScroll_ = 0; dirty(); }, true, 0, 42);
        }
        return;
    }
    // The clip and the button to change it.
    c_.text(it->f.title, {b.x + 24, b.y + 16, b.w - 220, 30}, {17, 600, cInk, 0, false, -.02f, true});
    std::wstring sub = it->f.game;
    if (it->ready) sub += L", " + std::to_wstring(it->info.height) + L"p a " + std::to_wstring((int)std::lround(it->info.fps)) + L" fps, " + lengthText(it->info.duration);
    c_.text(sub, {b.x + 24, b.y + 44, b.w - 220, 20}, {13, 400, cMute});
    float cw = c_.measure(L"Cambiar clip", {13.5f, 500}) + 34;
    button(b.right() - 22 - cw, b.y + 20, L"Cambiar clip", -1, idOf(151), [this] { sheet_ = ClipPick; sheetAt_ = now100(); sheetScroll_ = 0; dirty(); });

    // Before on the left, after on the right, with a line between them that can be dragged.
    Box room{b.x + 20, b.y + 80, b.w - 40, b.h - 80 - 76};
    float w = std::min(room.w, room.h * previewAspect_), h = w / previewAspect_;
    Box pic{std::round(room.x + (room.w - w) / 2), std::round(room.y + (room.h - h) / 2), std::round(w), std::round(h)};
    const float R = 20;
    c_.fill(pic, cBg, R);
    float fresh = anim(idOf(152), previewBusy_ ? .45f : 1, 10);
    if (after_ && before_) {
        float sx = pic.x + pic.w * split_;
        c_.image(after_.Get(), pic, R, fresh);
        c_.clip({pic.x, pic.y, sx - pic.x, pic.h});
        c_.image(before_.Get(), pic, R, fresh);
        c_.unclip();
        c_.fill({sx - 1, pic.y, 2, pic.h}, cOn);
        c_.circle(sx, pic.y + pic.h / 2, 17, cOn);
        c_.line(sx - 6, pic.y + pic.h / 2 - 5, sx - 10, pic.y + pic.h / 2, cBg, 2);
        c_.line(sx - 10, pic.y + pic.h / 2, sx - 6, pic.y + pic.h / 2 + 5, cBg, 2);
        c_.line(sx + 6, pic.y + pic.h / 2 - 5, sx + 10, pic.y + pic.h / 2, cBg, 2);
        c_.line(sx + 10, pic.y + pic.h / 2, sx + 6, pic.y + pic.h / 2 + 5, cBg, 2);
        auto label = [&](const std::wstring& s, bool right) {
            float lw = c_.measure(s, {12.5f, 600}) + 22;
            Box k{right ? pic.right() - 12 - lw : pic.x + 12, pic.y + 12, lw, 28};
            c_.fill(k, cBg, 14, .78f);
            c_.text(s, {k.x, k.y, k.w, 27}, {12.5f, 600, cInk, 1});
        };
        if (split_ > .12f) label(L"Original", false);
        if (split_ < .88f) label(L"Con blur", true);
        Hit k{pic, idOf(153), nullptr, nullptr, nullptr, (LPCWSTR)IDC_SIZEWE, L""};
        k.drag = [this, pic](float x, float, int) { split_ = std::clamp((x - pic.x) / pic.w, 0.f, 1.f); dirty(); };
        hits_.push_back(k);
    } else if (it->thumb) c_.image(it->thumb.Get(), pic, R, .5f);
    else if (!it->failed) work_.want({{Work::Thumb, it->f.path, L"", 0, 0, 0, 0, 0, false, it->f.written}});
    if (const BlurJob* j = jobFor(it->f.path)) working(pic, *j, std::clamp(pic.h * .2f, 48.f, 88.f), idOf(155));
    if (jobFor(it->f.path)) {
    } else if (previewBusy_ || (!after_ && !previewFailed_)) {  // a turning arc while the graphics card works
        float t = (float)((now100() % (12 * kSecond / 10)) / (12e6 / 10.0));
        c_.circle(pic.x + pic.w / 2, pic.y + pic.h / 2, 30, cBg, .7f);
        c_.arc(pic.x + pic.w / 2, pic.y + pic.h / 2, 18, t, .3f, cOn, 3.5f);
        moving_ = true;
    } else if (previewFailed_ && !after_) c_.text(L"No pude hacer la vista previa. Mirá el registro en Configuración.", pic, {14, 400, cMute, 1});

    // When in the clip the preview is taken.
    if (!it->ready || it->info.duration <= 0) return;
    float y = b.bottom() - 46, x0 = b.x + 24 + 60, x1 = b.right() - 24 - 60;
    c_.text(lengthText(std::floor(blurAt_)), {b.x + 24, y - 14, 54, 28}, {13, 500, cInk});
    c_.text(lengthText(it->info.duration), {x1 + 6, y - 14, 54, 28}, {13, 500, cMute, 2});
    float at = x0 + (x1 - x0) * (float)std::clamp(blurAt_ / it->info.duration, 0.0, 1.0);
    c_.fill({x0, y - 3, x1 - x0, 6}, cRaised2, 3);
    c_.fill({x0, y - 3, at - x0, 6}, cOn, 3);
    int id = idOf(154);
    float k = anim(id, hot(id) || pressed_ == id ? 1 : 0);
    c_.circle(at, y, 8 + 3 * k, cOn);
    Hit s{{x0 - 12, y - 16, x1 - x0 + 24, 32}, id, nullptr, nullptr, nullptr, (LPCWSTR)IDC_HAND, L""};
    double dur = it->info.duration;
    s.drag = [this, x0, x1, dur](float x, float, int) {
        blurAt_ = std::clamp((double)(x - x0) / (x1 - x0), 0.0, 1.0) * dur;
        wantPreview();
    };
    hits_.push_back(s);
}

void Gallery::blurOptions(Box b) {
    c_.fill(b, cPanel, 22);
    c_.text(L"Blur", {b.x + 22, b.y + 14, b.w - 44, 34}, {15, 600, cInk, 0, false, -.01f, true});
    float x = b.x + 22, R = b.right() - 18, y = b.y + 58;
    auto row = [&](const wchar_t* name, const std::wstring& help) {
        c_.text(name, {x, y, b.w - 44, 20}, {14.5f, 600});
        if (!help.empty()) c_.text(help, {x, y + 19, b.w - 44, 18}, {12.5f, 400, cMute});
        y += help.empty() ? 26 : 44;
    };
    row(L"Fps del video", L"");
    segments<int>(R, y, idOf(160), {{30, L"30"}, {60, L"60"}, {120, L"120"}}, set_.blurFps, [this](int v) { set_.blurFps = v; changed(); wantPreview(); });
    y += 52;
    // Three ready-made looks. The numbers behind them are still there, under "Ajustar a mano".
    struct Look { int amount; const wchar_t *name, *help; };
    static const Look looks[] = {
        {50, L"Suave", L"Un toque de movimiento, casi no se nota."},
        {100, L"Cine", L"Como una cámara de cine: el punto justo."},
        {200, L"Fuerte", L"Estelas largas, para edits."},
    };
    int look = -1;
    for (int k = 0; k < 3; k++) if (set_.blurInterpolate && set_.blurAmount == looks[k].amount) look = k;
    bool manual = blurManual_ || look < 0;
    row(L"Estilo", look >= 0 ? looks[look].help : L"A mano: con los números de abajo.");
    segments<int>(R, y, idOf(164), {{0, looks[0].name}, {1, looks[1].name}, {2, looks[2].name}}, look, [this](int v) {
        static const int amounts[] = {50, 100, 200};
        set_.blurAmount = amounts[v];
        set_.blurInterpolate = true;
        changed();
        wantPreview();
    });
    y += 50;
    {
        int id = idOf(165);
        float hv = anim(id, hot(id) ? 1 : 0);
        std::wstring s = manual ? L"Ocultar los ajustes a mano" : L"Ajustar a mano";
        float sw = c_.measure(s, {13, 500}) + 4;
        c_.text(s, {x, y, sw, 24}, {13, 500, mixColor(cMute, cInk, hv)});
        hit({x - 4, y - 4, sw + 8, 32}, id, [this, manual] { blurManual_ = !manual; dirty(); });
        y += 34;
    }
    if (manual) {
        row(L"Cantidad", L"Cuánto se estira el movimiento");
        segments<int>(R, y, idOf(161), {{50, L"Poco"}, {100, L"Normal"}, {150, L"Mucho"}, {200, L"Máximo"}}, set_.blurAmount, [this](int v) { set_.blurAmount = v; changed(); wantPreview(); });
        y += 52;
        c_.text(L"Interpolar", {x, y, b.w - 100, 20}, {14.5f, 600});
        c_.text(L"Inventa los cuadros del medio: más suave", {x, y + 19, b.w - 100, 18}, {12.5f, 400, cMute});
        toggle(R - 36, y + 9, set_.blurInterpolate, idOf(162), [this] { set_.blurInterpolate = !set_.blurInterpolate; changed(); wantPreview(); });
        y += 58;
    }

    auto it = blurItem();
    if (it && it->ready) {
        int fps = (int)std::lround(it->info.fps);
        std::wstring note = fps >= 100 ? L"Tu clip es de " + std::to_wstring(fps) + L" fps: ideal para blur." : L"Tu clip es de " + std::to_wstring(fps) + L" fps. Grabá a 120 (en Configuración) y el blur sale más suave.";
        if (set_.blurFps > fps && !set_.blurInterpolate) note = L"Sin interpolar, el video no puede tener más fps que el clip.";
        c_.text(note, {x, y, b.w - 44, 40}, {13, 400, cMute, 0, true});
    }
    float by = std::max(y + 52, b.bottom() - 22 - 48), bw = b.w - 44;
    int id = idOf(163);
    const BlurJob* busy = it ? jobFor(it->f.path) : nullptr;
    bool can = it && it->ready && !busy;
    float t = anim(id, hot(id) && can ? 1 : 0);
    c_.fill({x, by, bw, 48}, can ? mixColor(cOn, 0xD4D4D4, t) : cRaised, 24);
    std::wstring label = busy ? (busy->state == L"espera" ? L"En cola" : L"Blureando, " + std::to_wstring(busy->progress / 10) + L"%") : L"Blurear este clip";
    c_.icon(IBlur, x + bw / 2 - c_.measure(label, {15, 700}) / 2 - 16, by + 15, 18, can ? cBg : cDim, 2.2f);
    c_.text(label, {x + 12, by, bw, 47}, {15, 700, can ? cBg : cDim, 1});
    if (can) hit({x, by, bw, 48}, id, [this] { enqueueBlur(); });
    if (can) tip(L"Reemplaza al original cuando termina");
}

void Gallery::blurQueue(Box b) {
    c_.fill(b, cPanel, 22);
    c_.text(L"Cola", {b.x + 22, b.y + 14, b.w - 44, 34}, {15, 600, cInk, 0, false, -.01f, true});
    std::vector<BlurJob*> shown;
    for (auto it = jobs_.rbegin(); it != jobs_.rend(); ++it) shown.push_back(&*it);  // newest first
    if (shown.empty()) {
        c_.text(L"Lo que mandes a blurear aparece acá. Cuando termina, reemplaza al clip original.", {b.x + 22, b.y + 54, b.w - 44, 60}, {13.5f, 400, cMute, 0, true});
        return;
    }
    Box area{b.x, b.y + 56, b.w, b.h - 64};
    c_.clip(area);
    float y = area.y;
    for (auto* j : shown) {
        if (y > area.bottom()) break;
        Box r{b.x + 8, y, b.w - 16, 58};
        y += 60;
        size_t s = j->in.find_last_of(L'\\') + 1, d = j->in.find_last_of(L'.');
        std::wstring stem = j->in.substr(s, d == std::wstring::npos || d < s ? std::wstring::npos : d - s);
        SYSTEMTIME when{};
        std::wstring game = j->in.substr(0, s ? s - 1 : 0);
        game = game.substr(game.find_last_of(L'\\') + 1);
        std::wstring name = clipTitle(game, stem, &when);
        float cx = r.x + 28, cy = r.y + 29;
        std::wstring sub;
        bool working = j->state == L"trabajando", done = j->state == L"listo", bad = j->state == L"error";
        c_.circle(cx, cy, 19, cRaised2);
        if (working) {
            float p = j->progress / 1000.f;
            c_.arc(cx, cy, 19, 0, std::max(.02f, p), cOn, 3);
            c_.text(std::to_wstring(j->progress / 10) + L"%", {cx - 19, cy - 10, 38, 19}, {11, 600, cInk, 1});
            sub = L"Blureando a " + std::to_wstring(j->fps) + L" fps";
            moving_ = true;
        } else if (done) {
            c_.circle(cx, cy, 19, cOn);
            c_.icon(ICheck, cx - 9, cy - 9, 18, cBg, 2.4f);
            sub = L"Listo, a " + std::to_wstring(j->fps) + L" fps";
        } else if (bad) {
            c_.icon(IClose, cx - 8, cy - 8, 16, cBad, 2.2f);
            sub = j->error.empty() ? L"Falló" : j->error;
        } else {
            c_.icon(IBlur, cx - 9, cy - 9, 18, cMute, 2);
            sub = L"En espera";
        }
        int id = idOf(170, (int)(j->made % 9000));
        bool over = r.has(mx_, my_) && !modal();
        float rw = r.w - 58 - (over || done ? 84 : 12);
        c_.text(name, {r.x + 56, r.y + 9, rw, 20}, {14, 600, cInk});
        c_.text(sub, {r.x + 56, r.y + 29, rw, 18}, {12.5f, 400, bad ? cBad : cMute});
        std::wstring file = j->file, out = j->out;
        DWORD pid = j->pid;
        if (done) iconButton(r.right() - 80, r.y + 11, IPlay, id + 1, [this, out] { rescan(); if (auto i = find(out)) openClip(i); else toast(L"Ese clip ya no está"); });
        if (over || done) iconButton(r.right() - 42, r.y + 11, working ? IClose : ITrash, id + 2, [this, file, pid, working] {
            if (working)
                if (HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
                    TerminateProcess(p, 1);
                    CloseHandle(p);
                }
            DeleteFileW(file.c_str());
            nextBlur();
            refreshJobs();
        });
    }
    c_.unclip();
}

}  // namespace ui
