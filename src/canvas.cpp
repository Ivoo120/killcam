#include "canvas.h"
#include "resource.h"

#include <d3dcompiler.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

const char kShader[] = R"(
Texture2D py : register(t0); Texture2D pu : register(t1); Texture2D pv : register(t2);
SamplerState smp : register(s0);
cbuffer C : register(b0) { float4 rv; float4 range; };   // rv: r from v, g from u, g from v, b from u; range: y offset, y gain, c gain, -
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD; };
V vs(uint id : SV_VertexID) { float2 t = float2((id << 1) & 2, id & 2); V o; o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = t; return o; }
float4 ps(V i) : SV_Target {
    float y = (py.Sample(smp, i.uv).r - range.x) * range.y;
    float u = (pu.Sample(smp, i.uv).r - 0.50196) * range.z, v = (pv.Sample(smp, i.uv).r - 0.50196) * range.z;
    return float4(saturate(float3(y + rv.x * v, y + rv.y * u + rv.z * v, y + rv.w * u)), 1);
}
)";

struct FontData { void* p; DWORD n; };
FontData fontResource(int id) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    return r ? FontData{LockResource(LoadResource(nullptr, r)), SizeofResource(nullptr, r)} : FontData{nullptr, 0};
}

}  // namespace

bool Canvas::init(HWND w) {
    wnd_ = w;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, (void**)d2_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw_.GetAddressOf()))) return false;
    fonts();
    D2D1_STROKE_STYLE_PROPERTIES sp{};
    sp.startCap = sp.endCap = sp.dashCap = D2D1_CAP_STYLE_ROUND;
    sp.lineJoin = D2D1_LINE_JOIN_ROUND;
    sp.miterLimit = 10;
    d2_->CreateStrokeStyle(&sp, nullptr, 0, &round_);
    for (int i = 0; i < ICount; i++) {
        ComPtr<ID2D1GeometrySink> s;
        d2_->CreatePathGeometry(&icons_[i]);
        icons_[i]->Open(&s);
        bool open = false;
        const char* p = kIcons[i];
        while (*p) {
            char c = *p++;
            if (c == ' ') continue;
            float v[6];
            int n = c == 'C' ? 6 : c == 'Z' ? 0 : 2;
            for (int k = 0; k < n; k++) v[k] = strtof(p, (char**)&p);
            if (c == 'M') {
                if (open) s->EndFigure(D2D1_FIGURE_END_OPEN);
                s->BeginFigure({v[0], v[1]}, D2D1_FIGURE_BEGIN_FILLED);
                open = true;
            } else if (c == 'L') s->AddLine({v[0], v[1]});
            else if (c == 'C') s->AddBezier({{v[0], v[1]}, {v[2], v[3]}, {v[4], v[5]}});
            else if (c == 'Z' && open) {
                s->EndFigure(D2D1_FIGURE_END_CLOSED);
                open = false;
            }
        }
        if (open) s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->Close();
    }
    return device() && target();
}

// Outfit travels inside the .exe. If an old Windows cannot load it from memory, Segoe UI takes its place.
void Canvas::fonts() {
    ComPtr<IDWriteFactory5> f5;
    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    ComPtr<IDWriteFontSetBuilder1> set;
    ComPtr<IDWriteFontSet> done;
    ComPtr<IDWriteFontCollection1> col;
    for (int id : {IDR_FONT400, IDR_FONT500, IDR_FONT600, IDR_FONT700, IDR_FONT800}) {
        FontData d = fontResource(id);
        DWORD n = 0;
        if (d.p) AddFontMemResourceEx(d.p, d.n, nullptr, &n);  // for the two text fields, which are plain Windows controls
    }
    if (FAILED(dw_.As(&f5)) || FAILED(f5->CreateInMemoryFontFileLoader(&loader)) || FAILED(f5->RegisterFontFileLoader(loader.Get()))) return;
    if (FAILED(f5->CreateFontSetBuilder(&set))) return;
    for (int id : {IDR_FONT400, IDR_FONT500, IDR_FONT600, IDR_FONT700, IDR_FONT800}) {
        FontData d = fontResource(id);
        ComPtr<IDWriteFontFile> file;
        if (!d.p || FAILED(loader->CreateInMemoryFontFileReference(dw_.Get(), d.p, d.n, nullptr, &file)) || FAILED(set->AddFontFile(file.Get()))) return;
    }
    if (FAILED(set->CreateFontSet(&done)) || FAILED(f5->CreateFontCollectionFromFontSet(done.Get(), &col))) return;
    UINT32 idx;
    BOOL found = FALSE;
    col->FindFamilyName(L"Outfit", &idx, &found);
    if (!found) return;
    fonts_ = col;
    family_ = L"Outfit";
}

HFONT Canvas::gdiFont(float size, int weight) {
    bool own = family_ == L"Outfit";
    const wchar_t* face = own ? (weight >= 700 ? L"Outfit" : weight >= 600 ? L"Outfit SemiBold" : weight >= 500 ? L"Outfit Medium" : L"Outfit") : L"Segoe UI";
    return CreateFontW(-(int)std::lround(size * scale()), 0, 0, 0, own ? (weight >= 700 ? FW_BOLD : FW_NORMAL) : weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
}

bool Canvas::device() {
    HRESULT hr = E_FAIL;
    for (auto type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        hr = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, dev_.ReleaseAndGetAddressOf(), nullptr, ctx_.ReleaseAndGetAddressOf());
        if (SUCCEEDED(hr)) break;
    }
    ComPtr<IDXGIDevice> dx;
    if (FAILED(hr) || FAILED(dev_.As(&dx)) || FAILED(d2_->CreateDevice(dx.Get(), d2dev_.ReleaseAndGetAddressOf()))) return logLine("gallery: no graphics device %08lx", (unsigned long)hr), false;
    d2dev_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, g_.ReleaseAndGetAddressOf());
    g_->CreateSolidColorBrush(D2D1_COLOR_F{1, 1, 1, 1}, brush_.ReleaseAndGetAddressOf());

    if (HMODULE lib = LoadLibraryW(L"d3dcompiler_47.dll")) {
        auto compile = (pD3DCompile)(void*)GetProcAddress(lib, "D3DCompile");
        ComPtr<ID3DBlob> a, b, e;
        if (compile && SUCCEEDED(compile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &a, &e)) && SUCCEEDED(compile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &b, e.ReleaseAndGetAddressOf()))) {
            dev_->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, vs_.ReleaseAndGetAddressOf());
            dev_->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, ps_.ReleaseAndGetAddressOf());
        } else logLine("gallery: video shader did not compile");
    }
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    dev_->CreateSamplerState(&sd, smp_.ReleaseAndGetAddressOf());
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 32;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev_->CreateBuffer(&bd, nullptr, cb_.ReleaseAndGetAddressOf());
    srcW_ = srcH_ = vidW_ = vidH_ = 0;
    videoReady_ = false;

    ComPtr<IDXGIAdapter> ad;
    ComPtr<IDXGIFactory> fa;
    dx->GetAdapter(&ad);
    ad->GetParent(__uuidof(IDXGIFactory), (void**)fa.GetAddressOf());
    DXGI_SWAP_CHAIN_DESC s{};
    s.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    s.SampleDesc.Count = 1;
    s.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    s.BufferCount = 1;
    s.OutputWindow = wnd_;
    s.Windowed = TRUE;
    s.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;  // the kind that gets along with ordinary child controls
    hr = fa->CreateSwapChain(dev_.Get(), &s, swap_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return logLine("gallery: swap chain %08lx", (unsigned long)hr), false;
    fa->MakeWindowAssociation(wnd_, DXGI_MWA_NO_ALT_ENTER);
    return true;
}

bool Canvas::target() {
    RECT r;
    GetClientRect(wnd_, &r);
    w_ = std::max<int>(1, r.right);
    h_ = std::max<int>(1, r.bottom);
    UINT d = 96;
    using Fn = UINT(WINAPI*)(HWND);
    static auto dpi = (Fn)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (dpi) d = dpi(wnd_);
    dpi_ = d ? (float)d : 96.f;
    g_->SetTarget(nullptr);
    back_.Reset();
    if (FAILED(swap_->ResizeBuffers(0, w_, h_, DXGI_FORMAT_UNKNOWN, 0))) return false;
    ComPtr<IDXGISurface> s;
    if (FAILED(swap_->GetBuffer(0, __uuidof(IDXGISurface), (void**)s.GetAddressOf()))) return false;
    D2D1_BITMAP_PROPERTIES1 p{};
    p.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE};
    p.dpiX = p.dpiY = dpi_;
    p.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    if (FAILED(g_->CreateBitmapFromDxgiSurface(s.Get(), &p, &back_))) return false;
    g_->SetTarget(back_.Get());
    g_->SetDpi(dpi_, dpi_);
    return true;
}

void Canvas::resize() {
    if (swap_) target();
}

void Canvas::begin(uint32_t color) {
    g_->BeginDraw();
    g_->SetTransform(D2D1_MATRIX_3X2_F{{{1, 0, 0, 1, 0, 0}}});
    D2D1_COLOR_F c{(color >> 16 & 255) / 255.f, (color >> 8 & 255) / 255.f, (color & 255) / 255.f, 1};
    g_->Clear(&c);
}

bool Canvas::end() {
    HRESULT a = g_->EndDraw(), b = swap_->Present(1, 0);
    if (a == (HRESULT)D2DERR_RECREATE_TARGET || b == DXGI_ERROR_DEVICE_REMOVED || b == DXGI_ERROR_DEVICE_RESET) {
        logLine("gallery: graphics device reset");
        g_->SetTarget(nullptr);
        back_.Reset();
        device() && target();
        return false;
    }
    return true;
}

void Canvas::clip(const Box& b) { g_->PushAxisAlignedClip(b, D2D1_ANTIALIAS_MODE_ALIASED); }
void Canvas::unclip() { g_->PopAxisAlignedClip(); }
void Canvas::move(float dx, float dy) { g_->SetTransform(D2D1_MATRIX_3X2_F{{{1, 0, 0, 1, dx, dy}}}); }

ID2D1SolidColorBrush* Canvas::brush(uint32_t c, float a) {
    brush_->SetColor(D2D1_COLOR_F{(c >> 16 & 255) / 255.f, (c >> 8 & 255) / 255.f, (c & 255) / 255.f, a * fade_});
    return brush_.Get();
}

void Canvas::fill(const Box& b, uint32_t color, float radius, float alpha) {
    if (b.w <= 0 || b.h <= 0) return;
    if (radius > 0) g_->FillRoundedRectangle(D2D1_ROUNDED_RECT{b, radius, radius}, brush(color, alpha));
    else g_->FillRectangle(b, brush(color, alpha));
}
void Canvas::frame(const Box& b, uint32_t color, float radius, float width, float alpha) {
    Box i = b.in(width / 2);
    g_->DrawRoundedRectangle(D2D1_ROUNDED_RECT{i, radius, radius}, brush(color, alpha), width);
}
void Canvas::line(float x0, float y0, float x1, float y1, uint32_t color, float width, float alpha) { g_->DrawLine({x0, y0}, {x1, y1}, brush(color, alpha), width); }
void Canvas::circle(float x, float y, float r, uint32_t color, float alpha) { g_->FillEllipse(D2D1_ELLIPSE{{x, y}, r, r}, brush(color, alpha)); }

void Canvas::icon(Icon i, float x, float y, float size, uint32_t color, float stroke, bool solid) {
    D2D1_MATRIX_3X2_F old, m;
    g_->GetTransform(&old);
    float k = size / 24;
    m = {{{k, 0, 0, k, x + old._31, y + old._32}}};
    g_->SetTransform(m);
    if (solid) g_->FillGeometry(icons_[i].Get(), brush(color, 1));
    g_->DrawGeometry(icons_[i].Get(), brush(color, 1), stroke, round_.Get());
    g_->SetTransform(old);
}

void Canvas::arc(float x, float y, float r, float from, float turn, uint32_t color, float width, float alpha) {
    if (std::abs(turn) < .0005f) return;
    if (std::abs(turn) >= .9995f) {
        g_->DrawEllipse(D2D1_ELLIPSE{{x, y}, r, r}, brush(color, alpha), width);
        return;
    }
    auto at = [&](float t) { float a = (t - .25f) * 6.2831853f; return D2D1_POINT_2F{x + std::cos(a) * r, y + std::sin(a) * r}; };
    ComPtr<ID2D1PathGeometry> p;
    ComPtr<ID2D1GeometrySink> s;
    d2_->CreatePathGeometry(&p);
    p->Open(&s);
    s->BeginFigure(at(from), D2D1_FIGURE_BEGIN_HOLLOW);
    int n = std::max(2, (int)(std::abs(turn) * 110));
    for (int i = 1; i <= n; i++) s->AddLine(at(from + turn * i / n));
    s->EndFigure(D2D1_FIGURE_END_OPEN);
    s->Close();
    g_->DrawGeometry(p.Get(), brush(color, alpha), width, round_.Get());
}

// A dial of which the last quarter comes out as a piece of its own: that piece is the clip.
void Canvas::mark(float x, float y, float size, float alpha, float drawn, float spin, float piece) {
    float k = size / 100, cx = x + size / 2, cy = y + size / 2, was = fade_;
    fade_ *= alpha;
    float ring = std::clamp(drawn * 1.6f, 0.f, 1.f), out = std::clamp(drawn * 2.6f - 1.6f, 0.f, 1.f);
    out = piece >= 0 ? piece : 1 - std::pow(1 - out, 3.f);
    const float R = 49, r = 26.5f;
    auto wedge = [&](float from, float turn, float inner, float outer) {  // a slice of a ring, with straight ends
        if (turn <= .001f) return;
        auto at = [&](float t, float d) { float a = (t + spin - .25f) * 6.2831853f; return D2D1_POINT_2F{cx + std::cos(a) * d * k, cy + std::sin(a) * d * k}; };
        ComPtr<ID2D1PathGeometry> p;
        ComPtr<ID2D1GeometrySink> s;
        d2_->CreatePathGeometry(&p);
        p->Open(&s);
        s->BeginFigure(at(from, outer), D2D1_FIGURE_BEGIN_FILLED);
        int n = std::max(2, (int)(turn * 90));
        for (int i = 1; i <= n; i++) s->AddLine(at(from + turn * i / n, outer));
        for (int i = n; i >= 0; i--) s->AddLine(at(from + turn * i / n, inner));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        g_->FillGeometry(p.Get(), brush(0xFFFFFF, 1));
    };
    wedge(0, std::min(.75f, ring), r, R);
    if (ring > .75f) wedge(.75f, ring - .75f, r * (1 - out), R + (r - R) * out);
    fade_ = was;
}

void Canvas::dashed(const Box& b, uint32_t color, float radius) {
    ComPtr<ID2D1StrokeStyle> st;
    D2D1_STROKE_STYLE_PROPERTIES p{};
    p.miterLimit = 10;
    p.dashStyle = D2D1_DASH_STYLE_DASH;
    d2_->CreateStrokeStyle(&p, nullptr, 0, &st);
    Box i = b.in(.5f);
    g_->DrawRoundedRectangle(D2D1_ROUNDED_RECT{i, radius, radius}, brush(color, 1), 1, st.Get());
}

IDWriteTextFormat* Canvas::format(const Style& st) {
    bool title = false;
    int weight = st.title ? std::max(st.weight, 700) : st.weight;  // titles are simply bolder
    int key = ((int)(st.size * 4) * 10 + weight / 100) * 2 + title;
    auto& f = formats_[key];
    if (!f) {
        dw_->CreateTextFormat(title ? L"Unbounded" : family_.c_str(), fonts_.Get(), (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, st.size, L"es-ar", &f);
        if (f) f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    return f.Get();
}

ComPtr<IDWriteTextLayout> Canvas::layout(const std::wstring& s, const Style& st, float w, float h) {
    ComPtr<IDWriteTextLayout> l;
    IDWriteTextFormat* f = format(st);
    if (!f || FAILED(dw_->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, std::max(0.f, w), std::max(0.f, h), &l))) return nullptr;
    l->SetTextAlignment(st.align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER : st.align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    ComPtr<IDWriteTextLayout1> l1;
    float space = st.tight != 0 ? st.tight : st.size < 14.5f ? .012f : 0;  // small letters need a little air
    if (space != 0 && SUCCEEDED(l.As(&l1))) l1->SetCharacterSpacing(0, space * st.size, 0, DWRITE_TEXT_RANGE{0, (UINT32)s.size()});
    l->SetWordWrapping(st.wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (!st.wrap) {
        ComPtr<IDWriteInlineObject> dots;
        DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (SUCCEEDED(dw_->CreateEllipsisTrimmingSign(f, &dots))) l->SetTrimming(&t, dots.Get());
    }
    return l;
}

float Canvas::text(const std::wstring& s, const Box& b, const Style& st) {
    auto l = layout(s, st, b.w, b.h);
    if (!l) return 0;
    g_->DrawTextLayout({b.x, b.y}, l.Get(), brush(st.color, 1), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return m.width;
}

float Canvas::measure(const std::wstring& s, const Style& st) {
    auto l = layout(s, st, 4000, 100);
    DWRITE_TEXT_METRICS m{};
    if (l) l->GetMetrics(&m);
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

void Canvas::refresh(ComPtr<ID2D1Bitmap>& b, const uint32_t* px, int w, int h) {
    D2D1_SIZE_U s = b ? b->GetPixelSize() : D2D1_SIZE_U{0, 0};
    if ((int)s.width == w && (int)s.height == h) {
        b->CopyFromMemory(nullptr, px, w * 4);
        return;
    }
    D2D1_BITMAP_PROPERTIES bp{{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}, 96, 96};
    g_->CreateBitmap(D2D1_SIZE_U{(UINT32)w, (UINT32)h}, px, w * 4, &bp, b.ReleaseAndGetAddressOf());
}

Picture Canvas::words(const std::wstring& s) {
    Picture o;
    const float size = 96, pad = 14;
    Style st{size, 700};
    auto l = layout(s, st, 3600, size * 1.4f);
    DWRITE_TEXT_METRICS m{};
    if (!l) return o;
    l->GetMetrics(&m);
    int w = std::clamp((int)std::ceil(m.width + pad * 2), 8, 3700), h = (int)(size * 1.4f + pad);
    D2D1_BITMAP_PROPERTIES1 p{};
    p.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
    p.dpiX = p.dpiY = 96;
    p.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET;
    ComPtr<ID2D1DeviceContext> g;
    ComPtr<ID2D1Bitmap1> t, read;
    ComPtr<ID2D1SolidColorBrush> b;
    D2D1_SIZE_U sz{(UINT32)w, (UINT32)h};
    if (FAILED(d2dev_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g)) || FAILED(g->CreateBitmap(sz, nullptr, 0, &p, &t))) return o;
    p.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    if (FAILED(g->CreateBitmap(sz, nullptr, 0, &p, &read))) return o;
    g->SetTarget(t.Get());
    g->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    g->BeginDraw();
    D2D1_COLOR_F none{0, 0, 0, 0};
    g->Clear(&none);
    g->CreateSolidColorBrush(D2D1_COLOR_F{0, 0, 0, .09f}, &b);
    for (float d : {2.f, 4.f, 6.f}) for (int i = 0; i < 8; i++) g->DrawTextLayout({pad + d * std::cos(i * .7854f), pad / 2 + 2 + d * std::sin(i * .7854f)}, l.Get(), b.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
    b->SetColor(D2D1_COLOR_F{1, 1, 1, 1});
    g->DrawTextLayout({pad, pad / 2}, l.Get(), b.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
    D2D1_MAPPED_RECT mr{};
    if (FAILED(g->EndDraw()) || FAILED(read->CopyFromBitmap(nullptr, t.Get(), nullptr)) || FAILED(read->Map(D2D1_MAP_OPTIONS_READ, &mr))) return o;
    o.width = w;
    o.height = h;
    o.bgra.resize((size_t)w * h);
    for (int y = 0; y < h; y++) memcpy(&o.bgra[(size_t)y * w], mr.bits + (size_t)y * mr.pitch, (size_t)w * 4);
    read->Unmap();
    return o;
}

static Picture fromWic(IWICImagingFactory* f, IWICBitmapSource* s, int longest) {
    Picture o;
    UINT w = 0, h = 0;
    s->GetSize(&w, &h);
    if (!w || !h) return o;
    ComPtr<IWICBitmapSource> src = s;
    ComPtr<IWICFormatConverter> c;
    if (FAILED(f->CreateFormatConverter(&c)) || FAILED(c->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return o;
    src = c;
    ComPtr<IWICBitmapScaler> z;
    double k = (double)longest / std::max(w, h);
    if (k < 1) {
        w = std::max(1, (int)std::lround(w * k));
        h = std::max(1, (int)std::lround(h * k));
        if (FAILED(f->CreateBitmapScaler(&z)) || FAILED(z->Initialize(src.Get(), w, h, WICBitmapInterpolationModeFant))) return o;
        src = z;
    }
    o.bgra.resize((size_t)w * h);
    if (FAILED(src->CopyPixels(nullptr, w * 4, w * h * 4, (BYTE*)o.bgra.data()))) return {};
    o.width = w;
    o.height = h;
    return o;
}

static ComPtr<IWICImagingFactory> wic() {
    static ComPtr<IWICImagingFactory> f;
    if (!f) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), (void**)f.GetAddressOf());
    return f;
}

Picture readImage(const std::wstring& path, int longest) {
    auto f = wic();
    ComPtr<IWICBitmapDecoder> d;
    ComPtr<IWICBitmapFrameDecode> r;
    if (!f || FAILED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) || FAILED(d->GetFrame(0, &r))) return {};
    return fromWic(f.Get(), r.Get(), longest);
}

Picture programIcon(const std::wstring& path) {
    Picture o;
    HICON h = nullptr;
    auto f = wic();
    if (!f || path.find(L'\\') == std::wstring::npos) return o;
    if (PrivateExtractIconsW(path.c_str(), 0, 64, 64, &h, nullptr, 1, 0) != 1 || !h) return o;
    ComPtr<IWICBitmap> b;
    if (SUCCEEDED(f->CreateBitmapFromHICON(h, &b))) o = fromWic(f.Get(), b.Get(), 64);
    DestroyIcon(h);
    return o;
}

ComPtr<ID2D1Bitmap> Canvas::bitmap(const Picture& p, bool seeThrough) {
    ComPtr<ID2D1Bitmap> b;
    if (!p.width) return b;
    D2D1_BITMAP_PROPERTIES bp{{DXGI_FORMAT_B8G8R8A8_UNORM, seeThrough ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE}, 96, 96};
    g_->CreateBitmap(D2D1_SIZE_U{(UINT32)p.width, (UINT32)p.height}, p.bgra.data(), p.width * 4, &bp, &b);
    return b;
}

void Canvas::image(ID2D1Bitmap* b, const Box& to, float radius, float alpha) {
    if (!b) return;
    D2D1_SIZE_F s = b->GetSize();
    ComPtr<ID2D1BitmapBrush> br;
    D2D1_BITMAP_BRUSH_PROPERTIES p{D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR};
    float k = std::max(to.w / s.width, to.h / s.height);
    D2D1_BRUSH_PROPERTIES bp{alpha * fade_, D2D1_MATRIX_3X2_F{{{k, 0, 0, k, to.x + (to.w - s.width * k) / 2, to.y + (to.h - s.height * k) / 2}}}};
    if (FAILED(g_->CreateBitmapBrush(b, &p, &bp, &br))) return;
    if (radius > 0) g_->FillRoundedRectangle(D2D1_ROUNDED_RECT{to, radius, radius}, br.Get());
    else g_->FillRectangle(to, br.Get());
}

void Canvas::image(ID2D1Bitmap* b, const Box& to, const Box& from) {
    D2D1_RECT_F t = to, f = from;
    if (b) g_->DrawBitmap(b, t, fade_, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &f);
}

void Canvas::setVideo(const AVFrame* f, float wDip, float hDip) {
    if (!f || !vs_ || !ps_ || (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)) return;
    if (f->width != srcW_ || f->height != srcH_) {
        for (int i = 0; i < 3; i++) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = i ? (f->width + 1) / 2 : f->width;
            d.Height = i ? (f->height + 1) / 2 : f->height;
            d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
            d.Format = DXGI_FORMAT_R8_UNORM;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev_->CreateTexture2D(&d, nullptr, plane_[i].ReleaseAndGetAddressOf()))) return;
            dev_->CreateShaderResourceView(plane_[i].Get(), nullptr, planeView_[i].ReleaseAndGetAddressOf());
        }
        srcW_ = f->width;
        srcH_ = f->height;
    }
    int w = std::max(2, (int)std::lround(wDip * scale())), h = std::max(2, (int)std::lround(hDip * scale()));
    if (w != vidW_ || h != vidH_) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<IDXGISurface> s;
        D2D1_BITMAP_PROPERTIES1 p{};
        p.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE};
        p.dpiX = p.dpiY = 96;
        if (FAILED(dev_->CreateTexture2D(&d, nullptr, vid_.ReleaseAndGetAddressOf())) || FAILED(dev_->CreateRenderTargetView(vid_.Get(), nullptr, vidTarget_.ReleaseAndGetAddressOf())) || FAILED(vid_.As(&s)) || FAILED(g_->CreateBitmapFromDxgiSurface(s.Get(), &p, vidBitmap_.ReleaseAndGetAddressOf()))) return;
        vidW_ = w;
        vidH_ = h;
    }
    for (int i = 0; i < 3; i++) ctx_->UpdateSubresource(plane_[i].Get(), 0, nullptr, f->data[i], f->linesize[i], 0);
    bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
    bool hd = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720);
    float c[8] = {hd ? 1.5748f : 1.402f, hd ? -.1873f : -.3441f, hd ? -.4681f : -.7141f, hd ? 1.8556f : 1.772f, full ? 0 : 16 / 255.f, full ? 1 : 255 / 219.f, full ? 1 : 255 / 224.f, 0};
    ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, c, 0, 0);
    ID3D11ShaderResourceView* v[3] = {planeView_[0].Get(), planeView_[1].Get(), planeView_[2].Get()};
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->IASetInputLayout(nullptr);
    ctx_->VSSetShader(vs_.Get(), nullptr, 0);
    ctx_->GSSetShader(nullptr, nullptr, 0);
    ctx_->PSSetShader(ps_.Get(), nullptr, 0);
    ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx_->PSSetSamplers(0, 1, smp_.GetAddressOf());
    ctx_->PSSetShaderResources(0, 3, v);
    ctx_->RSSetState(nullptr);
    ctx_->RSSetViewports(1, &vp);
    ctx_->OMSetBlendState(nullptr, nullptr, ~0u);
    ctx_->OMSetDepthStencilState(nullptr, 0);
    ctx_->OMSetRenderTargets(1, vidTarget_.GetAddressOf(), nullptr);
    ctx_->Draw(3, 0);
    ID3D11ShaderResourceView* none[3] = {};
    ID3D11RenderTargetView* noRt = nullptr;
    ctx_->PSSetShaderResources(0, 3, none);
    ctx_->OMSetRenderTargets(1, &noRt, nullptr);
    videoReady_ = true;
}

void Canvas::video(const Box& to, float radius) {
    if (videoReady_) image(vidBitmap_.Get(), to, radius);
}
