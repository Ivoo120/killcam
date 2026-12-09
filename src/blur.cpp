#include "blur.h"
#include "buffer.h"
#include "library.h"
#include "media.h"
#include "video.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <map>

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- jobs

std::wstring blurFolder() {
    std::wstring d = dataFolder() + L"\\blur";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

std::wstring previewFile() { return blurFolder() + L"\\vista.bgra"; }

bool BlurJob::load(const std::wstring& f) {
    file = f;
    if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    wchar_t t[2048];
    auto text = [&](const wchar_t* k) {
        GetPrivateProfileStringW(L"Blur", k, L"", t, 2048, f.c_str());
        return std::wstring(t);
    };
    auto num = [&](const wchar_t* k, int d) { return (int)GetPrivateProfileIntW(L"Blur", k, d, f.c_str()); };
    in = text(L"entrada");
    out = text(L"salida");
    fps = std::clamp(num(L"fps", 60), 24, 240);
    amount = std::clamp(num(L"cantidad", 100), 10, 300);
    interpolate = num(L"interpolar", 1);
    replace = num(L"reemplazar", 0);
    std::wstring a = text(L"momento");
    at = a.empty() ? -1 : _wtof(a.c_str());
    state = text(L"estado");
    progress = num(L"progreso", 0);
    pid = num(L"proceso", 0);
    error = text(L"error");
    made = wcstoull(text(L"creado").c_str(), nullptr, 10);
    return !in.empty();
}

void BlurJob::set(const wchar_t* k, const std::wstring& v) const { WritePrivateProfileStringW(L"Blur", k, v.c_str(), file.c_str()); }

void BlurJob::save() const {
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) {  // so that names in any alphabet survive
        HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        DWORD n;
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, "\xFF\xFE", 2, &n, nullptr);
            CloseHandle(h);
        }
    }
    set(L"entrada", in);
    set(L"salida", out);
    set(L"fps", std::to_wstring(fps));
    set(L"cantidad", std::to_wstring(amount));
    set(L"interpolar", interpolate ? L"1" : L"0");
    set(L"reemplazar", replace ? L"1" : L"0");
    if (at >= 0) set(L"momento", std::to_wstring(at));
    set(L"estado", state);
    set(L"progreso", std::to_wstring(progress));
    set(L"proceso", std::to_wstring(pid));
    set(L"error", error);
    set(L"creado", std::to_wstring(made));
}

std::vector<BlurJob> blurJobs() {
    std::vector<BlurJob> o;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((blurFolder() + L"\\*.ini").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return o;
    do {
        BlurJob j;
        if (wcscmp(d.cFileName, L"vista.ini") && j.load(blurFolder() + L"\\" + d.cFileName)) o.push_back(j);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    std::sort(o.begin(), o.end(), [](auto& a, auto& b) { return a.made < b.made; });
    return o;
}

bool alive(const BlurJob& j) {
    if (j.state != L"trabajando" || !j.pid) return false;
    HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, j.pid);
    if (!p) return false;
    bool on = WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    wchar_t path[MAX_PATH];
    DWORD n = MAX_PATH;
    if (on && QueryFullProcessImageNameW(p, 0, path, &n)) on = lower(path).find(L"killcam") != std::wstring::npos;  // the number may belong to someone else now
    CloseHandle(p);
    return on;
}

bool startBlur(const BlurJob& j, bool preview) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring line = L"\"" + std::wstring(self) + (preview ? L"\" --blur-vista \"" : L"\" --blur \"") + j.file + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
#ifdef KILLCAM_TEST
    wchar_t o[200];  // the simulated Windows needs other graphics libraries for this than for the window
    if (GetEnvironmentVariableW(L"KILLCAM_WORKER_DLLS", o, 200)) SetEnvironmentVariableW(L"WINEDLLOVERRIDES", o);
#endif
    if (!CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) {
        logLine("blur: could not start the worker: %lu", GetLastError());
        return false;
    }
    if (!preview) {
        j.set(L"estado", L"trabajando");
        j.set(L"proceso", std::to_wstring(pi.dwProcessId));
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void nextBlur() {
    HANDLE m = CreateMutexW(nullptr, FALSE, L"KillcamBlurQueue");
    WaitForSingleObject(m, 5000);
    auto jobs = blurJobs();
    bool busy = false;
    for (auto& j : jobs) {
        if (j.state != L"trabajando") continue;
        if (alive(j)) busy = true;
        else {  // its process is gone without saying why
            j.set(L"estado", L"error");
            j.set(L"error", L"Se cortó antes de terminar.");
        }
    }
    if (!busy)
        for (auto& j : jobs)
            if (j.state == L"espera") {
                startBlur(j, false);
                break;
            }
    ReleaseMutex(m);
    CloseHandle(m);
}

// ---------------------------------------------------------------- the graphics card

namespace {

const char kShader[] = R"(
Texture2D t0 : register(t0); Texture2D t1 : register(t1); Texture2D t2 : register(t2); Texture2D t3 : register(t3);
SamplerState lin : register(s0);
cbuffer C : register(b0) { float4 a; float4 b; float4 c; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD; };
V vs(uint id : SV_VertexID) {
    float2 t = float2((id << 1) & 2, id & 2);
    V o; o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = t; return o;
}
float4 S(Texture2D t, float2 uv) { return t.SampleLevel(lin, uv, 0); }

// Y, U, V planes to linear light. a: r from v, g from u, g from v, b from u. b: y offset, y gain, c gain.
float4 rgb(V i) : SV_Target {
    float y = (S(t0, i.uv).r - b.x) * b.y, u = (S(t1, i.uv).r - 0.50196) * b.z, v = (S(t2, i.uv).r - 0.50196) * b.z;
    float3 c = saturate(float3(y + a.x * v, y + a.y * u + a.z * v, y + a.w * u));
    return float4(pow(c, 2.2), 1);
}

// Brightness at a quarter of the size, for finding motion. a.xy: one texel of the Y plane.
float lum(V i) : SV_Target {
    float2 p = a.xy;
    return (S(t0, i.uv + float2(-p.x, -p.y)).r + S(t0, i.uv + float2(p.x, -p.y)).r + S(t0, i.uv + float2(-p.x, p.y)).r + S(t0, i.uv + float2(p.x, p.y)).r) * 0.25;
}
float halve(V i) : SV_Target { return S(t0, i.uv).r; }

// Where did this little square of A go in B? Searched around what the coarser level found.
// t0 A, t1 B, t2 coarser motion. a.xy: one texel; a.z: search radius; a.w: 1 if there is a coarser level.
float cost(float2 uv, float2 d) {
    float s = 0;
    [loop] for (int y = -2; y <= 2; y++) [loop] for (int x = -2; x <= 2; x++) {
        float2 o = float2(x, y) * a.xy;
        s += abs(S(t0, uv + o).r - S(t1, uv + o + d * a.xy).r);
    }
    return s / 25;
}
float4 search(V i) : SV_Target {
    float2 prior = a.w > 0 ? S(t2, i.uv).xy * 2 : float2(0, 0);
    float best = 1e9; float2 bd = prior; int r = (int)a.z;
    [loop] for (int y = -r; y <= r; y++) [loop] for (int x = -r; x <= r; x++) {
        float2 d = prior + float2(x, y);
        float k = cost(i.uv, d) + 0.0015 * length(float2(x, y));
        if (k < best) { best = k; bd = d; }
    }
    // Still things stay still: scores, the map, the crosshair.
    float still = cost(i.uv, float2(0, 0));
    if (still <= best + 0.004) return float4(0, 0, still, 1);
    float l = cost(i.uv, bd - float2(1, 0)), r2 = cost(i.uv, bd + float2(1, 0)), u = cost(i.uv, bd - float2(0, 1)), w = cost(i.uv, bd + float2(0, 1));
    float2 f = float2(l + r2 - 2 * best, u + w - 2 * best);
    float2 sub = float2(f.x > 1e-5 ? (l - r2) / (2 * f.x) : 0, f.y > 1e-5 ? (u - w) / (2 * f.y) : 0);
    return float4(bd + clamp(sub, -0.5, 0.5), best, 1);
}

// Evens out the motion, trusting neighbours that look alike and matched well. t0 motion, t1 A. a.xy: one texel.
float4 smooth(V i) : SV_Target {
    float l0 = S(t1, i.uv).r; float4 me = S(t0, i.uv);
    float2 sum = 0; float wsum = 0;
    [loop] for (int y = -2; y <= 2; y++) [loop] for (int x = -2; x <= 2; x++) {
        float2 uv = i.uv + float2(x, y) * a.xy;
        float4 f = S(t0, uv); float dl = S(t1, uv).r - l0;
        float w = exp(-dl * dl * 900 - f.z * 40 - (x * x + y * y) * 0.18);
        sum += f.xy * w; wsum += w;
    }
    return float4(sum / max(wsum, 1e-6), me.z, 1);
}

// One frame as it is. t0 picture; a.y weight.
float4 take(V i) : SV_Target { return S(t0, i.uv) * a.y; }

// A picture that never existed, at the moment t between A and B. t0 A, t1 B, t2 motion A to B, t3 motion B to A.
// a.x t, a.y weight, a.zw motion scale; b.xy one pixel; b.z how strictly A and B must agree about the motion.
float2 F(Texture2D t, float2 uv) { return S(t, uv).xy * a.zw; }
float4 synth(V i) : SV_Target {
    float t = a.x; float2 px = b.xy;
    float2 f01 = F(t2, i.uv), f10 = F(t3, i.uv);
    float2 ta = -(1 - t) * t * f01 + t * t * f10, tb = (1 - t) * (1 - t) * f01 - t * (1 - t) * f10;
    float2 pa = i.uv + ta * px, pb = i.uv + tb * px;
    float2 fa = F(t2, pa), fb = F(t3, pb);
    float ea = length(fa + F(t3, pa + fa * px)), eb = length(fb + F(t2, pb + fb * px));
    float wa = (1 - t) * max(exp(-ea * ea * b.z), 0.001), wb = t * max(exp(-eb * eb * b.z), 0.001);
    return (S(t0, pa) * wa + S(t1, pb) * wb) / (wa + wb) * a.y;
}

float4 finish(V i) : SV_Target { return float4(pow(saturate(S(t0, i.uv).rgb), 1 / 2.2), 1); }
)";

struct Target {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    int w = 0, h = 0;
};

class Gpu {
public:
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11PixelShader> rgb, lum, halve, search, smooth, take, synth, finish;

    std::string init() {
        D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = E_FAIL;
        for (UINT flags : {UINT(D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT), UINT(D3D11_CREATE_DEVICE_BGRA_SUPPORT)}) {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, lv, 4, D3D11_SDK_VERSION, dev.ReleaseAndGetAddressOf(), nullptr, ctx.ReleaseAndGetAddressOf());
            if (SUCCEEDED(hr)) break;
        }
        if (FAILED(hr)) return "no encontré la placa de video";
        ComPtr<IDXGIDevice> dx;
        if (SUCCEEDED(dev.As(&dx))) dx->SetGPUThreadPriority(-4);  // a game running at the same time comes first
        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(dev.As(&mt))) mt->SetMultithreadProtected(TRUE);
        HMODULE lib = LoadLibraryW(L"d3dcompiler_47.dll");
        auto compile = lib ? (pD3DCompile)(void*)GetProcAddress(lib, "D3DCompile") : nullptr;
        if (!compile) return "falta d3dcompiler_47.dll";
        auto blob = [&](const char* fn, const char* model) {
            ComPtr<ID3DBlob> o, e;
            if (FAILED(compile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, fn, model, 0, 0, &o, &e))) logLine("blur shader %s: %s", fn, e ? (const char*)e->GetBufferPointer() : "");
            return o;
        };
        auto v = blob("vs", "vs_4_0");
        if (!v) return "la placa de video no pudo preparar el blur";
        dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs_);
        struct P { const char* n; ComPtr<ID3D11PixelShader>* p; };
        for (P p : {P{"rgb", &rgb}, {"lum", &lum}, {"halve", &halve}, {"search", &search}, {"smooth", &smooth}, {"take", &take}, {"synth", &synth}, {"finish", &finish}}) {
            auto b = blob(p.n, "ps_4_0");
            if (!b || FAILED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, p.p->GetAddressOf()))) return "la placa de video no pudo preparar el blur";
        }
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        dev->CreateSamplerState(&sd, &smp_);
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 48;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        dev->CreateBuffer(&bd, nullptr, &cb_);
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        dev->CreateRasterizerState(&rd, &rs_);
        D3D11_BLEND_DESC bl{};
        auto& t = bl.RenderTarget[0];
        t.BlendEnable = TRUE;
        t.SrcBlend = t.DestBlend = t.SrcBlendAlpha = t.DestBlendAlpha = D3D11_BLEND_ONE;
        t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        t.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bl, &add_);
        return cb_ && smp_ && rs_ && add_ ? "" : "la placa de video no pudo preparar el blur";
    }

    Target make(int w, int h, DXGI_FORMAT f) {
        Target t;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = f;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &t.tex)) || FAILED(dev->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv)) || FAILED(dev->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv))) return {};
        t.w = w;
        t.h = h;
        return t;
    }

    ComPtr<ID3D11ShaderResourceView> plane(int w, int h, ComPtr<ID3D11Texture2D>& tex) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R8_UNORM;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11ShaderResourceView> v;
        if (SUCCEEDED(dev->CreateTexture2D(&d, nullptr, tex.ReleaseAndGetAddressOf()))) dev->CreateShaderResourceView(tex.Get(), nullptr, &v);
        return v;
    }

    void run(ID3D11PixelShader* ps, const Target& out, std::initializer_list<ID3D11ShaderResourceView*> in, std::initializer_list<float> k, bool add = false) {
        float c[12] = {};
        std::copy(k.begin(), k.begin() + std::min<size_t>(12, k.size()), c);
        ctx->UpdateSubresource(cb_.Get(), 0, nullptr, c, 0, 0);
        D3D11_VIEWPORT v{0, 0, (float)out.w, (float)out.h, 0, 1};
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(vs_.Get(), nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        ctx->PSSetSamplers(0, 1, smp_.GetAddressOf());
        ctx->RSSetState(rs_.Get());
        ctx->RSSetViewports(1, &v);
        ctx->OMSetBlendState(add ? add_.Get() : nullptr, nullptr, ~0u);
        ctx->OMSetRenderTargets(1, out.rtv.GetAddressOf(), nullptr);
        ID3D11ShaderResourceView* s[4] = {};
        std::copy(in.begin(), in.end(), s);
        ctx->PSSetShaderResources(0, 4, s);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none[4] = {};
        ID3D11RenderTargetView* noRt = nullptr;
        ctx->PSSetShaderResources(0, 4, none);
        ctx->OMSetRenderTargets(1, &noRt, nullptr);
    }

    // Pixels of an 8-bit picture, as blue, green, red, alpha.
    std::vector<uint32_t> read(const Target& t) {
        D3D11_TEXTURE2D_DESC d;
        t.tex->GetDesc(&d);
        d.BindFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st;
        std::vector<uint32_t> o;
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &st))) return o;
        ctx->CopyResource(st.Get(), t.tex.Get());
        if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return o;
        o.resize((size_t)t.w * t.h);
        for (int y = 0; y < t.h; y++) {
            auto* row = (const uint32_t*)((const uint8_t*)m.pData + (size_t)y * m.RowPitch);
            for (int x = 0; x < t.w; x++) {
                uint32_t v = row[x];  // red, green, blue, alpha in memory
                o[(size_t)y * t.w + x] = 0xFF000000 | (v & 0xFF) << 16 | (v & 0xFF00) | (v >> 16 & 0xFF);
            }
        }
        ctx->Unmap(st.Get(), 0);
        return o;
    }

private:
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11SamplerState> smp_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11RasterizerState> rs_;
    ComPtr<ID3D11BlendState> add_;
};

struct Pic {        // one frame of the clip, on the graphics card
    Target rgb;
    std::vector<Target> lum;  // finest first
};
struct Motion {     // between frame i and i + 1, both ways
    Target ab, ba;
};

struct Fail {
    std::string what;
};

class Blurrer {
public:
    Blurrer(const BlurJob& j) : job_(j) {}

    void prepare() {
        info_ = readInfo(job_.in);
        if (!info_.ok || info_.fps < 1 || info_.width < 16) throw Fail{"no pude leer el clip"};
        if (std::string e = gpu_.init(); !e.empty()) throw Fail{e};
        if (!reader_.open(job_.in, 0)) throw Fail{"no pude leer el clip"};
        w_ = info_.width & ~1;
        h_ = info_.height & ~1;
        fi_ = info_.fps;
        frames_ = std::max(1, (int)std::floor(info_.duration * fi_ + .5));
        // Pictures are invented until there are about a thousand per second: enough for a streak without steps.
        steps_ = job_.interpolate ? std::clamp((int)std::lround(960 / fi_), 1, 32) : 1;
        int lw = (w_ + 3) / 4, lh = (h_ + 3) / 4;
        while (levels_.size() < 6 && (levels_.empty() || (lw >= 40 && lh >= 24))) {
            levels_.push_back({lw, lh});
            lw = (lw + 1) / 2;
            lh = (lh + 1) / 2;
        }
        for (auto [x, y] : levels_) scratch_.push_back(gpu_.make(x, y, DXGI_FORMAT_R16G16B16A16_FLOAT));
        acc_ = gpu_.make(w_, h_, DXGI_FORMAT_R16G16B16A16_FLOAT);
        done_ = gpu_.make(w_, h_, DXGI_FORMAT_R8G8B8A8_UNORM);
        for (int i = 0; i < 3; i++) yuv_[i] = gpu_.plane(i ? w_ / 2 : w_, i ? h_ / 2 : h_, yuvTex_[i]);
        if (!acc_.tex || !done_.tex || !yuv_[2]) throw Fail{"no hay memoria suficiente en la placa de video"};
        logLine("blur: %dx%d at %.2f fps to %d fps, %d%%, %d steps per frame, motion in %d levels", w_, h_, fi_, job_.fps, job_.amount, steps_, (int)levels_.size());
    }

    int outputs() const { return std::max(1, (int)std::floor(info_.duration * job_.fps + 1e-6)); }

    // Makes result frame j in `done_`. The window of time blended is centred on the frame.
    void frame(int j) {
        double fo = job_.fps, centre = (j + .5) / fo, half = job_.amount / 100.0 / fo / 2, rate = fi_ * steps_;
        double last = (frames_ - 1) / fi_;
        int64_t m0 = (int64_t)std::ceil(std::max(0.0, centre - half) * rate - 1e-9), m1 = (int64_t)std::floor(std::min(last, centre + half) * rate - 1e-9);
        if (m1 < m0) m0 = m1 = std::clamp<int64_t>(std::llround(centre * rate), 0, (int64_t)(last * rate));
        forget((int)(m0 / steps_) - 1);
        float zero[4] = {}, wgt = 1.f / (float)(m1 - m0 + 1);
        gpu_.ctx->ClearRenderTargetView(acc_.rtv.Get(), zero);
        for (int64_t m = m0; m <= m1; m++) {
            int i = (int)(m / steps_), k = (int)(m % steps_);
            Pic* a = pic(i);
            if (!k || i + 1 >= frames_) {
                gpu_.run(gpu_.take.Get(), acc_, {a->rgb.srv.Get()}, {0, wgt}, true);
                continue;
            }
            Pic* b = pic(i + 1);
            if (a == b) {
                gpu_.run(gpu_.take.Get(), acc_, {a->rgb.srv.Get()}, {0, wgt}, true);
                continue;
            }
            Motion* mo = motion(i, a, b);
            float sigma = std::max(2.f, w_ / 300.f);
            gpu_.run(gpu_.synth.Get(), acc_, {a->rgb.srv.Get(), b->rgb.srv.Get(), mo->ab.srv.Get(), mo->ba.srv.Get()},
                     {(float)k / steps_, wgt, (float)w_ / levels_[0].first, (float)h_ / levels_[0].second, 1.f / w_, 1.f / h_, 1 / (2 * sigma * sigma)}, true);
        }
        gpu_.run(gpu_.finish.Get(), done_, {acc_.srv.Get()}, {});
    }

    // The frame nearest to the middle of result frame j, untouched, for comparing.
    void original(int j) {
        int i = std::clamp((int)std::lround((j + .5) / job_.fps * fi_), 0, frames_ - 1);
        float zero[4] = {};
        gpu_.ctx->ClearRenderTargetView(acc_.rtv.Get(), zero);
        gpu_.run(gpu_.take.Get(), acc_, {pic(i)->rgb.srv.Get()}, {0, 1}, true);
        gpu_.run(gpu_.finish.Get(), done_, {acc_.srv.Get()}, {});
    }

    void seek(double t) {
        reader_.seek(std::max(0.0, t));
        pics_.clear();
        motion_.clear();
        seen_ = -1;
        ended_ = false;
    }

    Gpu gpu_;
    Target done_;
    MediaInfo info_;
    int w_ = 0, h_ = 0;

private:
    // Frame i, decoding forward until it is there. A missing number repeats the frame before it.
    Pic* pic(int i) {
        i = std::clamp(i, 0, frames_ - 1);
        while (!ended_ && seen_ < i) read();
        if (i > seen_) i = seen_;
        auto it = pics_.upper_bound(i);
        if (it == pics_.begin()) throw Fail{"no pude leer el clip"};
        return (--it)->second.get();
    }

    void read() {
        double t = 0;
        FramePtr f = reader_.next(&t);
        if (!f) {
            ended_ = true;
            if (seen_ < 0) throw Fail{"no pude leer el clip"};
            frames_ = seen_ + 1;
            return;
        }
        int i = (int)std::lround(t * fi_);
        if (i <= seen_) i = seen_ + 1;
        seen_ = i;
        if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) throw Fail{"este clip usa un formato de color que todavía no puedo blurear"};
        std::shared_ptr<Pic> p;
        if (!spare_.empty()) {
            p = spare_.back();
            spare_.pop_back();
        } else {
            p = std::make_shared<Pic>();
            p->rgb = gpu_.make(w_, h_, DXGI_FORMAT_R16G16B16A16_FLOAT);
            for (auto [x, y] : levels_) p->lum.push_back(gpu_.make(x, y, DXGI_FORMAT_R16_FLOAT));
            if (!p->rgb.tex || !p->lum.back().tex) throw Fail{"no hay memoria suficiente en la placa de video"};
        }
        for (int k = 0; k < 3; k++) gpu_.ctx->UpdateSubresource(yuvTex_[k].Get(), 0, nullptr, f->data[k], f->linesize[k], 0);
        bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
        bool hd = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720);
        gpu_.run(gpu_.rgb.Get(), p->rgb, {yuv_[0].Get(), yuv_[1].Get(), yuv_[2].Get()},
                 {hd ? 1.5748f : 1.402f, hd ? -.1873f : -.3441f, hd ? -.4681f : -.7141f, hd ? 1.8556f : 1.772f, full ? 0 : 16 / 255.f, full ? 1 : 255 / 219.f, full ? 1 : 255 / 224.f});
        gpu_.run(gpu_.lum.Get(), p->lum[0], {yuv_[0].Get()}, {1.f / w_, 1.f / h_});
        for (size_t l = 1; l < levels_.size(); l++) gpu_.run(gpu_.halve.Get(), p->lum[l], {p->lum[l - 1].srv.Get()}, {});
        pics_[i] = p;
    }

    // Frames that are no longer needed give their memory to the next ones.
    void forget(int before) {
        while (!pics_.empty() && pics_.begin()->first < before && std::next(pics_.begin()) != pics_.end() && std::next(pics_.begin())->first <= before) {
            auto p = pics_.begin()->second;
            pics_.erase(pics_.begin());
            bool used = false;
            for (auto& [k, q] : pics_) used = used || q == p;
            if (!used) spare_.push_back(p);
        }
        while (!motion_.empty() && motion_.begin()->first < before) {
            spareMotion_.push_back(motion_.begin()->second);
            motion_.erase(motion_.begin());
        }
    }

    Motion* motion(int i, Pic* a, Pic* b) {
        auto& m = motion_[i];
        if (m) return m.get();
        if (!spareMotion_.empty()) {
            m = spareMotion_.back();
            spareMotion_.pop_back();
        } else {
            m = std::make_shared<Motion>();
            m->ab = gpu_.make(levels_[0].first, levels_[0].second, DXGI_FORMAT_R16G16B16A16_FLOAT);
            m->ba = gpu_.make(levels_[0].first, levels_[0].second, DXGI_FORMAT_R16G16B16A16_FLOAT);
        }
        flow(a, b, m->ab);
        flow(b, a, m->ba);
        return m.get();
    }

    // Coarse to fine: each level searches a little around what the level above found.
    void flow(Pic* a, Pic* b, Target& out) {
        int top = (int)levels_.size() - 1;
        Target prev;
        for (int l = top; l >= 0; l--) {
            float tx = 1.f / levels_[l].first, ty = 1.f / levels_[l].second;
            Target& found = scratch_[l];
            gpu_.run(gpu_.search.Get(), found, {a->lum[l].srv.Get(), b->lum[l].srv.Get(), l < top ? prev.srv.Get() : nullptr}, {tx, ty, l == top ? 4.f : 2.f, l < top ? 1.f : 0.f});
            Target& dst = l ? smoothed(l) : out;
            gpu_.run(gpu_.smooth.Get(), dst, {found.srv.Get(), a->lum[l].srv.Get()}, {tx, ty});
            prev = dst;
        }
    }

    Target& smoothed(int l) {
        if (smooth_.size() < levels_.size()) smooth_.resize(levels_.size());
        if (!smooth_[l].tex) smooth_[l] = gpu_.make(levels_[l].first, levels_[l].second, DXGI_FORMAT_R16G16B16A16_FLOAT);
        return smooth_[l];
    }

    BlurJob job_;
    VideoReader reader_;
    double fi_ = 60;
    int frames_ = 1, steps_ = 1, seen_ = -1;
    bool ended_ = false;
    std::vector<std::pair<int, int>> levels_;
    std::vector<Target> scratch_, smooth_;
    Target acc_;
    ComPtr<ID3D11Texture2D> yuvTex_[3];
    ComPtr<ID3D11ShaderResourceView> yuv_[3];
    std::map<int, std::shared_ptr<Pic>> pics_;
    std::vector<std::shared_ptr<Pic>> spare_;
    std::map<int, std::shared_ptr<Motion>> motion_;
    std::vector<std::shared_ptr<Motion>> spareMotion_;
};

void tellWindow(bool preview, bool ok) {
    if (HWND w = FindWindowW(L"KillcamVentana", nullptr)) PostMessageW(w, GM_BLUR, preview, ok);
    else if (!preview)
        if (HWND r = FindWindowW(L"Killcam", nullptr)) PostMessageW(r, RM_BLURDONE, ok, 0);
}

}  // namespace

// ---------------------------------------------------------------- the worker

int runBlur(const std::wstring& file, bool preview) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    efficient(true);  // the graphics card does the work; the processor can take it easy next to a game
    // Windows' own H.264 encoder only works with COM in this mode, and the window process starts in the other one.
    CoUninitialize();
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    GetDesktopWindow();  // Wine only finds the graphics card once something has asked for the desktop; Windows does not mind
    BlurJob job;
    if (!job.load(file)) return 1;
    int64_t began = now100();
    std::string error;
    try {
        Blurrer b(job);
        b.prepare();
        if (preview) {
            int j = std::clamp((int)std::floor(job.at * job.fps), 0, b.outputs() - 1);
            b.seek(std::max(0.0, (j + .5) / job.fps - job.amount / 100.0 / job.fps - 1.0 / b.info_.fps));
            b.frame(j);
            auto after = b.gpu_.read(b.done_);
            b.original(j);
            auto before = b.gpu_.read(b.done_);
            std::wstring part = previewFile() + L".parcial";
            FILE* f = _wfopen(part.c_str(), L"wb");
            int32_t d[2] = {b.done_.w, b.done_.h};
            bool ok = f && !after.empty() && !before.empty() && fwrite(d, 4, 2, f) == 2 && fwrite(after.data(), 4, after.size(), f) == after.size() && fwrite(before.data(), 4, before.size(), f) == before.size();
            if (f) fclose(f);
            if (!ok || !MoveFileExW(part.c_str(), previewFile().c_str(), MOVEFILE_REPLACE_EXISTING)) throw Fail{"no pude guardar la vista previa"};
            logLine("blur preview at %.2f s in %.2f s", job.at, (now100() - began) / 1e7);
            tellWindow(true, true);
            return 0;
        }

        job.set(L"proceso", std::to_wstring(GetCurrentProcessId()));
        job.set(L"estado", L"trabajando");
        VideoBuffer video;
        FrameEncoder enc;
        int mbps = b.h_ <= 720 ? 14 : b.h_ <= 1080 ? 28 : 45;
        if (!enc.open(b.gpu_.dev.Get(), b.w_, b.h_, job.fps, (int)(mbps * 1'000'000 * std::max(.6, job.fps / 60.0)), &video)) throw Fail{"ningún codificador de video respondió"};
        int n = b.outputs();
        int64_t told = 0;
        for (int j = 0; j < n; j++) {
            b.frame(j);
            if (!enc.push(b.done_.srv.Get(), j)) throw Fail{"el codificador de video falló"};
            if (now100() - told > kSecond / 4) {
                told = now100();
                job.set(L"progreso", std::to_wstring(j * 990 / n));
                tellWindow(false, true);
            }
        }
        enc.finish();

        // The sound stays as it was: every track, and the one with everything.
        Clip clip;
        clip.video = video.copy(INT64_MIN / 4, INT64_MAX / 4, clip.format);
        clip.note = "killcam blur " + std::to_string(job.fps);
        std::atomic<bool> never{false};
        for (auto& t : b.info_.audio) clip.sounds.push_back({t.name, decodeTrack(job.in, t.stream, never), true});
        if (b.info_.mixStream >= 0) clip.mix = decodeTrack(job.in, b.info_.mixStream, never);
        size_t slash = job.in.find_last_of(L'\\'), dot = job.in.find_last_of(L'.');
        std::wstring stem = job.in.substr(0, dot == std::wstring::npos || dot < slash ? std::wstring::npos : dot);
        std::wstring out = freePath(stem + L" (blur " + std::to_wstring(job.fps) + L").mp4"), part = out + L".parcial";
        error = writeClip(part, clip);
        if (error.empty()) {
            copyFileTime(job.in, part);  // it keeps the date of the original, so it stays in its place in the list
            // The original goes away and the blurred one takes its name. If the window is still playing the
            // original, it waits a moment for it; if it never lets go, both are kept.
            bool replaced = false;
            if (job.replace)
                for (int k = 0; k < 40 && !replaced; k++) {
                    if (DeleteFileW(job.in.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) replaced = MoveFileExW(part.c_str(), job.in.c_str(), 0);
                    else Sleep(150);
                }
            if (replaced) out = job.in;
            else if (job.replace) logLine("blur: the original is in use, both are kept");
            if (!replaced && !MoveFileExW(part.c_str(), out.c_str(), 0)) error = "no se pudo dejar el archivo en la carpeta";
        }
        if (!error.empty()) {
            DeleteFileW(part.c_str());
            throw Fail{error};
        }
        job.set(L"salida", out);
        job.set(L"progreso", L"1000");
        job.set(L"estado", L"listo");
        logLine("blur %s -> %s: %d frames with %s in %.1f s", narrow(job.in).c_str(), narrow(out).c_str(), n, enc.name().c_str(), (now100() - began) / 1e7);
    } catch (const Fail& f) {
        error = f.what;
    }
    if (!error.empty()) {
        logLine("blur %s failed: %s", narrow(job.in).c_str(), error.c_str());
        if (preview) {
            tellWindow(true, false);
            return 1;
        }
        std::wstring e = widen(error);
        if (!e.empty()) e[0] = towupper(e[0]);
        job.set(L"estado", L"error");
        job.set(L"error", e + L".");
    }
    tellWindow(false, error.empty());
    nextBlur();
    return error.empty() ? 0 : 1;
}
