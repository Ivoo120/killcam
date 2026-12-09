#include "video.h"
#include "games.h"
#include "wgc.h"

#include <avrt.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <mmsystem.h>
#include <psapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
}

using Microsoft::WRL::ComPtr;

namespace {

struct FrameFree { void operator()(AVFrame* f) const { av_frame_free(&f); } };
using Frame = std::unique_ptr<AVFrame, FrameFree>;

std::string avText(int r) {
    char e[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(r, e, sizeof e);
    return e;
}

// ---------------------------------------------------------------- waiting

// Sleeps until an exact moment without spinning. Falls back to the classic timer on old Windows versions.
class Pacer {
public:
    Pacer() {
        t_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!t_) {
            t_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
            timeBeginPeriod(1);
            coarse_ = true;
        }
    }
    ~Pacer() {
        if (coarse_) timeEndPeriod(1);
        CloseHandle(t_);
    }
    void until(int64_t when, HANDLE wake) {
        int64_t left = when - now100();
        if (left <= 0) return;
        LARGE_INTEGER due;
        due.QuadPart = -left;
        SetWaitableTimer(t_, &due, 0, nullptr, nullptr, FALSE);
        HANDLE h[2] = {t_, wake};
        WaitForMultipleObjects(wake ? 2 : 1, h, FALSE, 1000);
    }

private:
    HANDLE t_ = nullptr;
    bool coarse_ = false;
};

// ---------------------------------------------------------------- colour conversion

const char kShader[] = R"(
Texture2D src : register(t0);
SamplerState smp : register(s0);
cbuffer Crop : register(b0) { float4 rect; float4 nudge; };   // rect: uv offset and size; nudge: chroma position
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD; };
V vs(uint id : SV_VertexID) {
    float2 t = float2((id << 1) & 2, id & 2);
    V o; o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = rect.xy + t * rect.zw; return o;
}
static const float3 W = float3(0.2126, 0.7152, 0.0722);   // BT.709, 16-235
float ps_y(V i) : SV_Target { return (16.0 + 219.0 * dot(src.Sample(smp, i.uv).rgb, W)) / 255.0; }
float2 ps_uv(V i) : SV_Target {
    float3 c = src.Sample(smp, i.uv + nudge.xy).rgb; float y = dot(c, W);
    return (128.0 + 224.0 * float2((c.b - y) / 1.8556, (c.r - y) / 1.5748)) / 255.0;
}
float4 ps_copy(V i) : SV_Target { return float4(src.Sample(smp, i.uv).rgb, 1); }
// The same two planes for a picture with transparency. Its colours come already multiplied by alpha; nudge.z is the opacity.
float4 ps_ly(V i) : SV_Target { float4 c = src.Sample(smp, i.uv) * nudge.z; return float4((16.0 * c.a + 219.0 * dot(c.rgb, W)) / 255.0, 0, 0, c.a); }
float4 ps_luv(V i) : SV_Target {
    float4 c = src.Sample(smp, i.uv) * nudge.z; float y = dot(c.rgb, W);
    return float4((128.0 * c.a + 224.0 * float2((c.b - y) / 1.8556, (c.r - y) / 1.5748)) / 255.0, 0, c.a);
}
)";

#ifdef KILLCAM_TEST
// Mesa 25's software GPU draws both planes of a video texture into the first one, so tests use two plain textures.
static ComPtr<ID3D11Texture2D> gPlane[2];
#endif

struct Layer {
    int id = 0;
    float x = 0, y = 0, w = 0, opacity = 1, aspect = 1;  // aspect: height / width, in pixels
    uint64_t written = 0;
    ComPtr<ID3D11ShaderResourceView> view;
};

class Converter {
public:
    bool init(ID3D11Device* dev) {
        dev_ = dev;
        dev->GetImmediateContext(&ctx_);
        HMODULE lib = LoadLibraryW(L"d3dcompiler_47.dll");
        auto compile = lib ? (pD3DCompile)(void*)GetProcAddress(lib, "D3DCompile") : nullptr;
        if (!compile) return logLine("d3dcompiler_47.dll is missing"), false;
        auto blob = [&](const char* fn, const char* model) {
            ComPtr<ID3DBlob> b, e;
            HRESULT hr = compile(kShader, sizeof kShader - 1, nullptr, nullptr, nullptr, fn, model, 0, 0, &b, &e);
            if (FAILED(hr)) logLine("shader %s: %08lx %s", fn, (unsigned long)hr, e ? (const char*)e->GetBufferPointer() : "");
            return b;
        };
        auto a = blob("vs", "vs_4_0"), b = blob("ps_y", "ps_4_0"), c = blob("ps_uv", "ps_4_0");
        if (!a || !b || !c) return false;
        dev->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &vs_);
        dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &py_);
        dev->CreatePixelShader(c->GetBufferPointer(), c->GetBufferSize(), nullptr, &puv_);
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        dev->CreateSamplerState(&sd, &smp_);
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 32;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        dev->CreateBuffer(&bd, nullptr, &cb_);
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        dev->CreateRasterizerState(&rd, &rs_);
        auto l = blob("ps_ly", "ps_4_0"), m = blob("ps_luv", "ps_4_0"), n = blob("ps_copy", "ps_4_0");
        if (!l || !m || !n) return false;
        dev->CreatePixelShader(l->GetBufferPointer(), l->GetBufferSize(), nullptr, &ply_);
        dev->CreatePixelShader(m->GetBufferPointer(), m->GetBufferSize(), nullptr, &pluv_);
        dev->CreatePixelShader(n->GetBufferPointer(), n->GetBufferSize(), nullptr, &pcopy_);
        dev->CreateBuffer(&bd, nullptr, &cbLayer_);
        D3D11_BLEND_DESC bl{};
        auto& t = bl.RenderTarget[0];
        t.BlendEnable = TRUE;
        t.SrcBlend = t.SrcBlendAlpha = D3D11_BLEND_ONE;
        t.DestBlend = t.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        t.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bl, &over_);
        return vs_ && py_ && puv_ && ply_ && pluv_ && pcopy_ && smp_ && cb_ && cbLayer_ && over_ && rs_;
    }

    // Reads what the window prepared for an image or a text: size, then pixels.
    bool load(Layer& l) {
        std::wstring p = layerFile(l.id);
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return false;
        uint64_t when = (uint64_t)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
        if (l.view && when == l.written) return true;
        FILE* f = _wfopen(p.c_str(), L"rb");
        if (!f) return false;
        int32_t d[2] = {};
        std::vector<uint32_t> px;
        bool ok = fread(d, 4, 2, f) == 2 && d[0] > 0 && d[1] > 0 && d[0] <= 4096 && d[1] <= 4096;
        if (ok) {
            px.resize((size_t)d[0] * d[1]);
            ok = fread(px.data(), 4, px.size(), f) == px.size();
        }
        fclose(f);
        if (!ok) return false;
        D3D11_TEXTURE2D_DESC t{};
        t.Width = d[0];
        t.Height = d[1];
        t.ArraySize = t.SampleDesc.Count = 1;
        t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        t.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(dev_->CreateTexture2D(&t, nullptr, &tex)) || FAILED(dev_->CreateShaderResourceView(tex.Get(), nullptr, l.view.ReleaseAndGetAddressOf()))) return false;
        ctx_->UpdateSubresource(tex.Get(), 0, nullptr, px.data(), d[0] * 4, 0);
        ctx_->GenerateMips(l.view.Get());
        l.aspect = (float)d[1] / d[0];
        l.written = when;
        return true;
    }

    // A small copy of the picture for the open window. It is read one turn later, so the graphics card never waits.
    void preview(ID3D11ShaderResourceView* from, Live* live) {
        float k = std::min({1.f, (float)kPreviewW / w_, (float)kPreviewH / h_});
        int w = std::max(2, (int)(w_ * k)), h = std::max(2, (int)(h_ * k));
        if (w != pw_ || h != ph_) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = w;
            d.Height = h;
            d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
            d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            d.BindFlags = D3D11_BIND_RENDER_TARGET;
            dev_->CreateTexture2D(&d, nullptr, small_.ReleaseAndGetAddressOf());
            if (!small_ || FAILED(dev_->CreateRenderTargetView(small_.Get(), nullptr, smallView_.ReleaseAndGetAddressOf()))) return;
            d.BindFlags = 0;
            d.Usage = D3D11_USAGE_STAGING;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            dev_->CreateTexture2D(&d, nullptr, read_.ReleaseAndGetAddressOf());
            pw_ = w;
            ph_ = h;
            waiting_ = false;
        }
        if (!read_) return;
        if (waiting_) {
            D3D11_MAPPED_SUBRESOURCE m;
            if (FAILED(ctx_->Map(read_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) return;
            int slot = (live->shot + 1) & 1;
            for (int y = 0; y < h; y++) memcpy(live->pixels[slot] + (size_t)y * w, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
            ctx_->Unmap(read_.Get(), 0);
            live->w[slot] = w;
            live->h[slot] = h;
            InterlockedIncrement(&live->shot);
        }
        begin(from);
        pass(pcopy_.Get(), smallView_.Get(), w, h);
        finish();
        ctx_->CopyResource(read_.Get(), small_.Get());
        waiting_ = true;
    }

    void crop(RECT r, int texW, int texH) {
        float c[8] = {(float)r.left / texW, (float)r.top / texH, float(r.right - r.left) / texW, float(r.bottom - r.top) / texH, 0, 0, 0, 0};
        c[4] = -0.5f * c[2] / std::max(1, w_);  // H.264 expects chroma aligned with the left luma sample
        ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, c, 0, 0);
    }
    void size(int w, int h) { w_ = w; h_ = h; }

    void draw(ID3D11ShaderResourceView* from, ID3D11RenderTargetView* y, ID3D11RenderTargetView* uv, const std::vector<Layer>& layers = {}) {
        begin(from);
        pass(py_.Get(), y, w_, h_);
        stack(layers, ply_.Get(), w_, h_, 0);
        ctx_->PSSetShaderResources(0, 1, &from);
        constants(cb_.Get());
        pass(puv_.Get(), uv, w_ / 2, h_ / 2);
        stack(layers, pluv_.Get(), w_ / 2, h_ / 2, -.5f / w_);
        finish();
    }

    void begin(ID3D11ShaderResourceView* from) {
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->IASetInputLayout(nullptr);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        constants(cb_.Get());
        ctx_->PSSetSamplers(0, 1, smp_.GetAddressOf());
        ctx_->RSSetState(rs_.Get());
        ctx_->PSSetShaderResources(0, 1, &from);
    }

    void finish() {
        ID3D11ShaderResourceView* none = nullptr;
        ID3D11RenderTargetView* noRt = nullptr;
        ctx_->PSSetShaderResources(0, 1, &none);
        ctx_->OMSetRenderTargets(1, &noRt, nullptr);
    }

    void forget() { views_.clear(); }

    // The two planes of an NV12 texture, as render targets. The encoder reuses a few textures, so their views are kept.
    bool views(ID3D11Texture2D* t, ComPtr<ID3D11RenderTargetView>& y, ComPtr<ID3D11RenderTargetView>& uv) {
#ifndef KILLCAM_TEST
        for (auto& v : views_)
            if (v.tex.Get() == t) {
                y = v.y;
                uv = v.uv;
                return true;
            }
        if (!make(t, y, uv)) return false;
        if (views_.size() > 32) views_.clear();
        views_.push_back({t, y, uv});
        return true;
    }

    bool make(ID3D11Texture2D* t, ComPtr<ID3D11RenderTargetView>& y, ComPtr<ID3D11RenderTargetView>& uv) {
#endif
#ifdef KILLCAM_TEST
        D3D11_TEXTURE2D_DESC pd{};
        t->GetDesc(&pd);
        pd.Format = DXGI_FORMAT_R8_UNORM;
        dev_->CreateTexture2D(&pd, nullptr, gPlane[0].ReleaseAndGetAddressOf());
        pd.Format = DXGI_FORMAT_R8G8_UNORM;
        pd.Width /= 2;
        pd.Height /= 2;
        dev_->CreateTexture2D(&pd, nullptr, gPlane[1].ReleaseAndGetAddressOf());
        return SUCCEEDED(dev_->CreateRenderTargetView(gPlane[0].Get(), nullptr, &y)) && SUCCEEDED(dev_->CreateRenderTargetView(gPlane[1].Get(), nullptr, &uv));
#endif
        // Windows 10 lets us name the plane. Before that, the view format alone decides it.
        HRESULT a, b;
        ComPtr<ID3D11Device3> d3;
        if (SUCCEEDED(dev_.As(&d3))) {
            D3D11_RENDER_TARGET_VIEW_DESC1 d{};
            d.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            ComPtr<ID3D11RenderTargetView1> v;
            d.Format = DXGI_FORMAT_R8_UNORM;
            a = d3->CreateRenderTargetView1(t, &d, &v);
            y = v;
            d.Format = DXGI_FORMAT_R8G8_UNORM;
            d.Texture2D.PlaneSlice = 1;
            b = d3->CreateRenderTargetView1(t, &d, v.ReleaseAndGetAddressOf());
            uv = v;
        } else {
            D3D11_RENDER_TARGET_VIEW_DESC d{};
            d.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            d.Format = DXGI_FORMAT_R8_UNORM;
            a = dev_->CreateRenderTargetView(t, &d, &y);
            d.Format = DXGI_FORMAT_R8G8_UNORM;
            b = dev_->CreateRenderTargetView(t, &d, &uv);
        }
        if (FAILED(a) || FAILED(b)) logLine("NV12 render target: %08lx %08lx", (unsigned long)a, (unsigned long)b);
        return SUCCEEDED(a) && SUCCEEDED(b);
    }

private:
    void constants(ID3D11Buffer* b) {
        ctx_->VSSetConstantBuffers(0, 1, &b);
        ctx_->PSSetConstantBuffers(0, 1, &b);
    }

    // Draws the layers into the plane that is already the target, last one in the list first.
    void stack(const std::vector<Layer>& layers, ID3D11PixelShader* ps, int w, int h, float shift) {
        if (layers.empty()) return;
        ctx_->OMSetBlendState(over_.Get(), nullptr, ~0u);
        ctx_->PSSetShader(ps, nullptr, 0);
        constants(cbLayer_.Get());
        for (size_t i = layers.size(); i--;) {
            const Layer& l = layers[i];
            float lw = l.w * w_, lh = lw * l.aspect;  // in pixels of the full picture, so the shape is right in both planes
            float c[8] = {0, 0, 1, 1, shift * w_ / std::max(1.f, lw), 0, l.opacity, 0};
            ctx_->UpdateSubresource(cbLayer_.Get(), 0, nullptr, c, 0, 0);
            D3D11_VIEWPORT v{l.x * w, l.y * h, l.w * w, lh * h / h_, 0, 1};
            ctx_->RSSetViewports(1, &v);
            ctx_->PSSetShaderResources(0, 1, l.view.GetAddressOf());
            ctx_->Draw(3, 0);
        }
        ctx_->OMSetBlendState(nullptr, nullptr, ~0u);
    }

    void pass(ID3D11PixelShader* ps, ID3D11RenderTargetView* rt, int w, int h) {
        D3D11_VIEWPORT v{0, 0, (float)w, (float)h, 0, 1};
        ctx_->OMSetRenderTargets(1, &rt, nullptr);
        ctx_->RSSetViewports(1, &v);
        ctx_->PSSetShader(ps, nullptr, 0);
        ctx_->Draw(3, 0);
    }
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> py_, puv_, ply_, pluv_, pcopy_;
    ComPtr<ID3D11BlendState> over_;
    ComPtr<ID3D11Texture2D> small_, read_;
    ComPtr<ID3D11RenderTargetView> smallView_;
    int pw_ = 0, ph_ = 0;
    bool waiting_ = false;
    struct Views { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11RenderTargetView> y, uv; };
    std::vector<Views> views_;
    ComPtr<ID3D11SamplerState> smp_;
    ComPtr<ID3D11Buffer> cb_, cbLayer_;
    ComPtr<ID3D11RasterizerState> rs_;
    int w_ = 0, h_ = 0;
};

// ---------------------------------------------------------------- encoder

class Encoder {
public:
    ~Encoder() { close(); }

    bool open(ID3D11Device* dev, UINT vendor, int w, int h, int fps, const EncodeOptions& o, VideoBuffer* out) {
        close();
        dev_ = dev;
        dev->GetImmediateContext(&ctx_);
        w_ = w; h_ = h; fps_ = fps; rate_ = o.bitrate; o_ = o; out_ = out;
        if (!makePool()) return false;
        // The chosen chip and format first. If they are not there, whatever this card has, and H.264 last of all.
        auto attempt = [&](bool hevc, int which) {
            bool nv = which == 1 || (which == 0 && vendor == 0x10DE), am = which == 2 || (which == 0 && vendor == 0x1002);
            bool ok = nv && (nvenc(hevc, true) || nvenc(hevc, false));
            ok = ok || (am && amf(hevc));
            return ok || mediaFoundation(hevc, true) || mediaFoundation(hevc, false);
        };
        bool hevc = o.codec == 1;
        bool ok = attempt(hevc, o.encoder) || (o.encoder && attempt(hevc, 0)) || (hevc && attempt(false, 0));
#ifdef KILLCAM_TEST
        ok = ok || tryOpen("mpeg4", false, {});
#endif
        if (!ok) return false;
        auto f = std::make_shared<VideoFormat>();
        f->par = avcodec_parameters_alloc();
        avcodec_parameters_from_context(f->par, c_);
        f->fps = fps;
        format_ = f;
        out->reset(f);
        static const char* modes[] = {"vbr", "cbr", "cq"};
        logLine("encoder: %s, %dx%d at %d fps, %d Mbps %s (cq %d), preset %d", name_.c_str(), w, h, fps, o.bitrate / 1'000'000, modes[o.rate], o.cq, o.preset);
        return true;
    }

    // A texture the encoder is not using, to draw the next picture into.
    Frame blank() {
        Frame f(av_frame_alloc());
        int r = av_hwframe_get_buffer(frames_, f.get(), 0);
        if (r < 0) {
            logLine("no free texture: %s", avText(r).c_str());
            return nullptr;
        }
        f->color_range = AVCOL_RANGE_MPEG;
        return f;
    }

    bool send(const AVFrame* f, int64_t pts, int64_t base, bool key, int64_t keep) {
        Frame in;
        if (onGpu_) in.reset(av_frame_clone(f));
        else in = readBack(f);
        if (!in) return false;
        in->pts = pts;
        in->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
        int r = avcodec_send_frame(c_, in.get());
        if (r == AVERROR(EAGAIN)) {
            receive(base, keep);
            r = avcodec_send_frame(c_, in.get());
        }
        if (r < 0) {
            logLine("encoder rejected a frame: %s", avText(r).c_str());
            return false;
        }
        return receive(base, keep);
    }

    void flush(int64_t base, int64_t keep) {
        if (!c_) return;
        avcodec_send_frame(c_, nullptr);
        receive(base, keep);
    }

    void close() {
        avcodec_free_context(&c_);
        av_buffer_unref(&frames_);
        av_buffer_unref(&device_);
        staging_.Reset();
        format_.reset();
    }
    bool isOpen() const { return c_ != nullptr; }
    const std::string& name() const { return name_; }

private:
    bool makePool() {
        device_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
        auto* d = (AVD3D11VADeviceContext*)((AVHWDeviceContext*)device_->data)->hwctx;
        d->device = dev_.Get();
        dev_->AddRef();
        int r = av_hwdevice_ctx_init(device_);
        if (r < 0) return logLine("video device: %s", avText(r).c_str()), false;
        frames_ = av_hwframe_ctx_alloc(device_);
        auto* f = (AVHWFramesContext*)frames_->data;
        f->format = AV_PIX_FMT_D3D11;
        f->sw_format = AV_PIX_FMT_NV12;
        f->width = w_;
        f->height = h_;
        ((AVD3D11VAFramesContext*)f->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
        r = av_hwframe_ctx_init(frames_);
        if (r < 0) return logLine("video textures: %s", avText(r).c_str()), false;
        return true;
    }

    AVCodecContext* base(const AVCodec* codec, bool gpu) {
        AVCodecContext* c = avcodec_alloc_context3(codec);
        c->width = w_;
        c->height = h_;
        c->time_base = {1, fps_};
        c->framerate = {fps_, 1};
        c->sample_aspect_ratio = {1, 1};
        if (o_.rate == 1) {  // constant: the same every second
            c->bit_rate = c->rc_max_rate = rate_;
            c->rc_buffer_size = rate_;
        } else if (o_.rate == 2) {  // constant quality: as much as each moment needs, up to the ceiling
            c->bit_rate = 0;
            c->rc_max_rate = rate_;
            c->rc_buffer_size = rate_ * 2;
        } else {
            c->bit_rate = rate_;
            c->rc_max_rate = rate_ + rate_ / 4;
            c->rc_buffer_size = rate_;
        }
        c->gop_size = fps_ / 2;  // a key frame every half second: that is how precise a lossless cut can be
        c->max_b_frames = 0;
        c->color_range = AVCOL_RANGE_MPEG;
        c->colorspace = AVCOL_SPC_BT709;
        c->color_primaries = AVCOL_PRI_BT709;
        c->color_trc = AVCOL_TRC_BT709;
        c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        c->pix_fmt = gpu ? AV_PIX_FMT_D3D11 : codec->id == AV_CODEC_ID_MPEG4 ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
        if (gpu) {
            c->sw_pix_fmt = AV_PIX_FMT_NV12;
            c->hw_frames_ctx = av_buffer_ref(frames_);
            c->hw_device_ctx = av_buffer_ref(device_);
        }
        return c;
    }

    using Options = std::vector<std::pair<std::string, std::string>>;
    bool tryOpen(const char* codecName, bool gpu, const Options& options) {
        const AVCodec* codec = avcodec_find_encoder_by_name(codecName);
        if (!codec) return false;
        AVCodecContext* c = base(codec, gpu);
        for (auto& [k, v] : options) {
            int r = av_opt_set(c->priv_data, k.c_str(), v.c_str(), 0);
            if (r < 0) logLine("%s: option %s=%s: %s", codecName, k.c_str(), v.c_str(), avText(r).c_str());
        }
        int r = avcodec_open2(c, codec, nullptr);
        if (r < 0) {
            logLine("%s did not open: %s", codecName, avText(r).c_str());
            avcodec_free_context(&c);
            return false;
        }
        c_ = c;
        onGpu_ = gpu;
        name_ = codecName;
        return true;
    }

    // No lookahead, no adaptive quantisation: those run on the same cores the game needs. Everything here happens
    // in the encoder chip of the card, which the game does not use: the presets trade only that chip's time.
    bool nvenc(bool hevc, bool tuned) {
        const char* name = hevc ? "hevc_nvenc" : "h264_nvenc";
        if (!tuned) return tryOpen(name, true, {{"preset", "p1"}, {"forced-idr", "1"}});
        static const char* presets[] = {"p2", "p4", "p6"};
        Options o = {{"preset", presets[o_.preset]}, {"tune", "hq"}, {"profile", hevc ? "main" : "high"}, {"rc", o_.rate == 1 ? "cbr" : "vbr"},
                     {"delay", "3"}, {"surfaces", "8"}, {"forced-idr", "1"}, {"no-scenecut", "1"}};
        if (o_.rate == 2) o.push_back({"cq", std::to_string(o_.cq)});
        if (o_.preset == 2) o.push_back({"multipass", "qres"});
        return tryOpen(name, true, o);
    }
    bool amf(bool hevc) {
        static const char* quality[] = {"speed", "balanced", "quality"};
        Options o = {{"usage", "transcoding"}, {"quality", quality[o_.preset]}, {"profile", hevc ? "main" : "high"}};
        if (o_.rate == 2) {
            std::string q = std::to_string(o_.cq);
            o.insert(o.end(), {{"rc", "cqp"}, {"qp_i", q}, {"qp_p", q}});
        } else o.push_back({"rc", o_.rate == 1 ? "cbr" : "vbr_peak"});
        return tryOpen(hevc ? "hevc_amf" : "h264_amf", true, o);
    }
    bool mediaFoundation(bool hevc, bool hardware) {
        Options o = {{"hw_encoding", hardware ? "1" : "0"}, {"scenario", "archive"}};
        if (o_.rate == 2) o.insert(o.end(), {{"rate_control", "quality"}, {"quality", std::to_string(std::clamp(100 - (o_.cq - 14) * 4, 30, 98))}});
        else o.push_back({"rate_control", o_.rate == 1 ? "cbr" : "pc_vbr"});
        return tryOpen(hevc ? "hevc_mf" : "h264_mf", false, o);
    }

    Frame readBack(const AVFrame* f) {
#ifdef KILLCAM_TEST
        Frame p(av_frame_alloc());
        p->format = AV_PIX_FMT_YUV420P;
        p->width = w_;
        p->height = h_;
        av_frame_get_buffer(p.get(), 0);
        for (int i = 0; i < 2; i++) {
            D3D11_TEXTURE2D_DESC d;
            gPlane[i]->GetDesc(&d);
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> st;
            dev_->CreateTexture2D(&d, nullptr, &st);
            ctx_->CopyResource(st.Get(), gPlane[i].Get());
            D3D11_MAPPED_SUBRESOURCE m;
            if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return nullptr;
            for (UINT y = 0; y < d.Height; y++) {
                auto* row = (const uint8_t*)m.pData + y * m.RowPitch;
                if (!i) memcpy(p->data[0] + y * p->linesize[0], row, w_);
                else for (UINT x = 0; x < d.Width; x++) p->data[1][y * p->linesize[1] + x] = row[x * 2], p->data[2][y * p->linesize[2] + x] = row[x * 2 + 1];
            }
            ctx_->Unmap(st.Get(), 0);
        }
        return p;
#endif
        auto* tex = (ID3D11Texture2D*)f->data[0];
        if (!staging_) {
            D3D11_TEXTURE2D_DESC d;
            tex->GetDesc(&d);
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = 0;
            d.MiscFlags = 0;
            d.ArraySize = 1;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev_->CreateTexture2D(&d, nullptr, &staging_))) return nullptr;
        }
        ctx_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, tex, (UINT)(intptr_t)f->data[1], nullptr);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return nullptr;
        Frame o(av_frame_alloc());
        o->format = AV_PIX_FMT_NV12;
        o->width = w_;
        o->height = h_;
        if (av_frame_get_buffer(o.get(), 0) >= 0) {
            auto* p = (const uint8_t*)m.pData;
            av_image_copy_plane(o->data[0], o->linesize[0], p, m.RowPitch, w_, h_);
            av_image_copy_plane(o->data[1], o->linesize[1], p + (size_t)m.RowPitch * h_, m.RowPitch, w_, h_ / 2);
        } else o.reset();
        ctx_->Unmap(staging_.Get(), 0);
        return o;
    }

    bool receive(int64_t base, int64_t keep) {
        for (;;) {
            std::shared_ptr<AVPacket> p(av_packet_alloc(), [](AVPacket* x) { av_packet_free(&x); });
            int r = avcodec_receive_packet(c_, p.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) return logLine("encoder: %s", avText(r).c_str()), false;
            // Some encoders only publish their header once the first picture is out.
            if (!format_->par->extradata_size && c_->extradata_size) avcodec_parameters_from_context(format_->par, c_);
            if (!format_->par->extradata_size) {
                size_t n = 0;
                if (uint8_t* e = av_packet_get_side_data(p.get(), AV_PKT_DATA_NEW_EXTRADATA, &n)) {
                    format_->par->extradata = (uint8_t*)av_mallocz(n + AV_INPUT_BUFFER_PADDING_SIZE);
                    memcpy(format_->par->extradata, e, n);
                    format_->par->extradata_size = (int)n;
                }
            }
            int64_t t = base + p->pts * kSecond / fps_;
            bool key = p->flags & AV_PKT_FLAG_KEY;
            out_->push({p, t, key}, keep);
        }
    }

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11Texture2D> staging_;
    AVBufferRef *device_ = nullptr, *frames_ = nullptr;
    AVCodecContext* c_ = nullptr;
    std::shared_ptr<VideoFormat> format_;
    VideoBuffer* out_ = nullptr;
    std::string name_;
    bool onGpu_ = true;
    int w_ = 0, h_ = 0, fps_ = 60, rate_ = 0;
    EncodeOptions o_;
};

// ---------------------------------------------------------------- screen

#ifdef KILLCAM_TEST
#include "testscreen.inc"
#endif

class Screen {
public:
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    UINT vendor = 0;
    RECT area{};       // where this screen sits on the desktop
    int width = 0, height = 0, hz = 0;

    // The device must live on the card that drives the screen, or Windows refuses to share the picture.
    bool open(HMONITOR m) {
        close();
#ifdef KILLCAM_TEST
        // The virtual test screen reports 0 Hz, which crashes DXVK's output list. Skip that list.
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(m, &mi);
        area = mi.rcMonitor;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return false;
        return duplicate();
#endif
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)factory.GetAddressOf()))) return false;
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; factory->EnumAdapters1(i, a.ReleaseAndGetAddressOf()) == S_OK; i++) {
            ComPtr<IDXGIOutput> o;
            for (UINT j = 0; a->EnumOutputs(j, o.ReleaseAndGetAddressOf()) == S_OK; j++) {
                DXGI_OUTPUT_DESC d;
                o->GetDesc(&d);
                if (d.Monitor != m) continue;
                DXGI_ADAPTER_DESC1 ad;
                a->GetDesc1(&ad);
                D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
                HRESULT hr = E_FAIL;
                for (UINT flags : {UINT(D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT), UINT(D3D11_CREATE_DEVICE_BGRA_SUPPORT)}) {
                    hr = D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, lv, 4, D3D11_SDK_VERSION, dev.ReleaseAndGetAddressOf(), nullptr, ctx.ReleaseAndGetAddressOf());
                    if (SUCCEEDED(hr)) break;
                }
                if (FAILED(hr)) return logLine("D3D11 device on %s: %08lx", narrow(ad.Description).c_str(), (unsigned long)hr), false;
                ComPtr<ID3D10Multithread> mt;
                if (SUCCEEDED(dev.As(&mt))) mt->SetMultithreadProtected(TRUE);
                // The work per frame is tiny; letting it cut in line avoids missed frames when the game fills the card.
                ComPtr<IDXGIDevice> dx;
                if (SUCCEEDED(dev.As(&dx))) dx->SetGPUThreadPriority(7);
                vendor = ad.VendorId;
                if (FAILED(o.As(&out_))) return false;
                hdr_ = false;
                ComPtr<IDXGIOutput6> o6;
                DXGI_OUTPUT_DESC1 d1;
                if (SUCCEEDED(o.As(&o6)) && SUCCEEDED(o6->GetDesc1(&d1))) hdr_ = d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                logLine("graphics card: %s (%04x)%s", narrow(ad.Description).c_str(), vendor, hdr_ ? ", HDR screen" : "");
                return duplicate();
            }
        }
        logLine("no graphics card drives that screen");
        return false;
    }

    bool duplicate() {
        letGo();
        dup_.Reset();
#ifdef KILLCAM_TEST
        dup_.Attach(new GdiDuplication(dev.Get(), area));
        HRESULT hr = S_OK;
#else
        DXGI_OUTPUT_DESC d;
        if (!out_ || FAILED(out_->GetDesc(&d))) return false;
        area = d.DesktopCoordinates;
        HRESULT hr = out_->DuplicateOutput(dev.Get(), &dup_);
#endif
        if (FAILED(hr)) {
            if (hr != last_) logLine("DuplicateOutput: %08lx", (unsigned long)hr);
            last_ = hr;
            return false;
        }
        last_ = S_OK;
        DXGI_OUTDUPL_DESC dd;
        dup_->GetDesc(&dd);
        width = dd.ModeDesc.Width;
        height = dd.ModeDesc.Height;
        hz = dd.ModeDesc.RefreshRate.Denominator ? (int)std::lround((double)dd.ModeDesc.RefreshRate.Numerator / dd.ModeDesc.RefreshRate.Denominator) : 0;
        if (dd.Rotation > DXGI_MODE_ROTATION_IDENTITY) logLine("the screen is rotated (%d): the clip will be too", (int)dd.Rotation);
        logLine("screen: %dx%d at %d Hz", width, height, hz);
        return true;
    }

    enum Result { New, Same, Lost };

    // Holding the picture until the next call is what Microsoft recommends: Windows then skips the copies in between.
    Result grab(UINT waitMs, ComPtr<ID3D11ShaderResourceView>& view) {
        if (!dup_) return Lost;
        letGo();
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> res;
        HRESULT hr = dup_->AcquireNextFrame(waitMs, &info, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return Same;
        if (FAILED(hr)) {
            logLine("screen lost: %08lx", (unsigned long)hr);
            dup_.Reset();
            return Lost;
        }
        held_ = true;
        if (!info.LastPresentTime.QuadPart && copied_) return Same;  // only the mouse moved
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(res.As(&tex))) return Same;
        if (FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, view.ReleaseAndGetAddressOf()))) {
            // Rare drivers hand out a picture that shaders cannot read: go through a copy.
            D3D11_TEXTURE2D_DESC d;
            tex->GetDesc(&d);
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            d.MiscFlags = 0;
            d.CPUAccessFlags = 0;
            d.Usage = D3D11_USAGE_DEFAULT;
            ComPtr<ID3D11Texture2D> t;
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &t))) return Same;
            ctx->CopyResource(t.Get(), tex.Get());
            if (FAILED(dev->CreateShaderResourceView(t.Get(), nullptr, view.ReleaseAndGetAddressOf()))) return Same;
        }
        copied_ = true;
        return New;
    }

    void letGo() {
        if (held_ && dup_) dup_->ReleaseFrame();
        held_ = false;
    }

    void close() {
        letGo();
        dup_.Reset();
        out_.Reset();
        ctx.Reset();
        dev.Reset();
        copied_ = false;
    }
    bool ready() const { return dup_ != nullptr; }

private:
    ComPtr<IDXGIOutput1> out_;
    ComPtr<IDXGIOutputDuplication> dup_;
    bool held_ = false, copied_ = false, hdr_ = false;
    HRESULT last_ = S_OK;
};

// The part of the screen that belongs to the game, inside the captured picture.
bool gameRect(const Target& t, const Screen& s, RECT& r) {
    if (!t.window) {
        r = {0, 0, s.width, s.height};
        return true;
    }
    POINT p{0, 0};
    if (!GetClientRect(t.window, &r) || !ClientToScreen(t.window, &p)) return false;
    OffsetRect(&r, p.x - s.area.left, p.y - s.area.top);
    RECT all{0, 0, s.width, s.height}, c;
    if (!IntersectRect(&c, &r, &all)) return false;
    r = c;
    return r.right - r.left >= 320 && r.bottom - r.top >= 200;
}

}  // namespace

EncodeOptions encodeOptions(const Settings& s) {
    EncodeOptions o;
    o.bitrate = s.bitrate();
    o.rate = s.rate;
    o.cq = s.cq;
    o.preset = s.preset;
    o.codec = s.codec;
    o.encoder = s.encoder;
    return o;
}

namespace {

void outputSize(const RECT& r, const Settings& s, int& w, int& h) {
    int sw = r.right - r.left, sh = r.bottom - r.top, most = s.height > 0 ? s.height : sh;  // 0: as the screen is
    h = std::min(sh, most);
    double aspect = (double)sw / sh;
    if (s.stretch && aspect < 1.7) {
        aspect = 16.0 / 9;
        h = most;
    }
    w = (int)std::lround(h * aspect);
    int widest = s.codec == 1 ? 8192 : 4096;  // H.264 stops at 4096 on most cards
    if (w > widest) {
        h = (int)std::lround(widest / aspect);
        w = widest;
    }
    w &= ~1;
    h &= ~1;
}

struct Usage {
    int64_t wall = now100(), cpu = read();
    static int64_t read() {
        FILETIME a, b, k, u;
        GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
        auto v = [](FILETIME f) { return ((int64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
        return v(k) + v(u);
    }
    double percent() {  // share of the whole processor, the number Task Manager shows
        int64_t w = now100(), c = read();
        double p = 100.0 * (c - cpu) / std::max<int64_t>(1, w - wall) / std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
        wall = w;
        cpu = c;
        return p;
    }
};

}  // namespace

// ---------------------------------------------------------------- recorder

void Recorder::start(const Target& t, const Settings& s, VideoBuffer* out, Live* live) {
    stop();
    target_ = t;
    s_ = s;
    out_ = out;
    live_ = live;
    setLayers(s.sources);
    keepSeconds(s.seconds);
    setProblem(L"");
    stop_ = false;
    wake_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this] { run(); });
}

void Recorder::stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    SetEvent(wake_);
    thread_.join();
    CloseHandle(wake_);
    wake_ = nullptr;
    out_->reset(nullptr);
}

std::wstring Recorder::problem() {
    std::lock_guard<std::mutex> l(m_);
    return problem_;
}

void Recorder::setProblem(const std::wstring& p) {
    std::lock_guard<std::mutex> l(m_);
    problem_ = p;
}

void Recorder::setLayers(const std::vector<Source>& sources) {
    std::lock_guard<std::mutex> l(m_);
    layers_.clear();
    for (auto& s : sources) if (s.isLayer() && s.on) layers_.push_back(s);
    layersVersion_++;
}

void Recorder::say(int state) {
    if (!live_) return;
    live_->state = problem().empty() ? state : Live::Problem;
    live_->kept = (LONG)std::min<int64_t>(out_->length() / 10000, s_.seconds * 1000);
}

void Recorder::run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    {
        Screen screen;
        Converter conv;
        Encoder enc;
        Pacer pacer;
        Usage usage;
        Frame last;
        RECT rect{}, want{};
        int64_t wantSince = 0;
        const int64_t base = now100();
        auto tick = [&](int64_t t) { return (t - base) * s_.fps / kSecond; };  // exact, so it never drifts in a long session
        int64_t k = 0, report = base + 60 * kSecond, fresh = 0, same = 0, late = 0, busy = 0, busyMax = 0;
        int64_t sayAt = 0, showAt = 0, frontSince = 0;
        WindowCapture window;           // while something covers the game
        bool windowFailed = false, covered = false;
        int texW = 0, texH = 0, cropW = 0, cropH = 0;
        int64_t lookAt = 0;
        std::vector<Layer> layers;
        int layersSeen = -1;
        HMONITOR monitor = nullptr;
        bool paused = false, key = true;
        int failures = 0;

        while (!stop_) {
            pacer.until(base + k * kSecond / s_.fps, wake_);
            if (stop_) break;
            int64_t began0 = now100();

            // Only the chosen program is ever recorded. If something covers it, its window is recorded by itself;
            // where Windows cannot do that, the recording freezes. Either way your chats stay out of it.
            // Looking at every window costs a little; ten times per second is enough to notice one in front of the game.
            if (began0 > lookAt) {
                lookAt = began0 + kSecond / 10;
                covered = target_.window && !inView(target_.window, target_.pid);
            }
            if (covered && screen.dev && !IsIconic(target_.window) && !windowFailed && !window.isOpen()) windowFailed = !window.open(screen.dev.Get(), target_.window);
            if (!covered) {
                if (!frontSince) frontSince = now100();
                if (window.isOpen() && now100() - frontSince > 3 * kSecond) window.close();
            } else frontSince = 0;
            bool whole = covered && window.isOpen();
            if (target_.window && !whole) {
                if (covered || IsIconic(target_.window)) {
                    paused = true;
                    say(Live::Hidden);
                    screen.letGo();
                    last.reset();
                    WaitForSingleObject(wake_, 100);
                    k = tick(now100()) + 1;
                    continue;
                }
            }
            if (paused) {
                paused = false;
                key = true;
            }

            HMONITOR m = target_.window ? MonitorFromWindow(target_.window, MONITOR_DEFAULTTONEAREST) : target_.monitor;
            if (m != monitor || !screen.dev) {
                last.reset();
                enc.close();
                monitor = nullptr;
                window.close();
                if (!screen.open(m) && !screen.dev) {
                    setProblem(L"No pude abrir la placa de video que maneja esa pantalla.");
                    WaitForSingleObject(wake_, 2000);
                    k = tick(now100()) + 1;
                    continue;
                }
                conv = Converter();
                layers.clear();
                layersSeen = -1;
                if (!conv.init(screen.dev.Get())) {
                    setProblem(L"La placa de video no pudo preparar la imagen.");
                    break;
                }
                monitor = m;
            }
            // Changing resolution, the Ctrl+Alt+Del screen or a game going full screen all drop the picture for a moment.
            if (!whole && !screen.ready() && !screen.duplicate()) {
                if (++failures == 20) setProblem(L"Windows no me deja ver la pantalla de este juego. Probá con ventana sin bordes.");
                WaitForSingleObject(wake_, 250);
                k = tick(now100()) + 1;
                continue;
            }

            int64_t began = now100();
            ComPtr<ID3D11ShaderResourceView> view;
            Screen::Result got;
            RECT r{};
            if (whole) {
                screen.letGo();
                auto g = window.grab(view, r, texW, texH);
                got = g == WindowCapture::New ? Screen::New : Screen::Same;
                if (g == WindowCapture::Lost) {
                    window.close();
                    windowFailed = true;
                }
                if (got == Screen::Same && !last) WaitForSingleObject(wake_, 5);
            } else {
                got = screen.grab(last ? 0 : 100, view);
                texW = screen.width;
                texH = screen.height;
            }
            if (got == Screen::Lost) {
                if (screen.dev && FAILED(screen.dev->GetDeviceRemovedReason())) {
                    logLine("the graphics driver restarted");
                    last.reset();
                    enc.close();
                    screen.close();
                }
                WaitForSingleObject(wake_, 50);
                k = tick(now100()) + 1;
                continue;
            }
            if (failures >= 20) setProblem(L"");
            failures = 0;

            if (got == Screen::New) {
                if (!whole && !gameRect(target_, screen, r)) {
                    k++;
                    continue;
                }
                // Follow the window if it moves; restart the encoder only when its size settles on something new.
                int w, h;
                bool resized = r.right - r.left != rect.right - rect.left || r.bottom - r.top != rect.bottom - rect.top;
                if (resized && enc.isOpen()) {
                    if (!EqualRect(&r, &want)) {
                        want = r;
                        wantSince = began;
                    }
                    if (began - wantSince < kSecond / 2) {
                        k++;
                        continue;
                    }
                }
                if (!enc.isOpen() || resized) {
                    outputSize(r, s_, w, h);
                    last.reset();
                    if (!enc.open(screen.dev.Get(), screen.vendor, w, h, s_.fps, encodeOptions(s_), out_)) {
                        setProblem(L"Ningún codificador de video respondió. Actualizá el driver de la placa y probá de nuevo.");
                        break;
                    }
                    conv.size(w, h);
                    conv.forget();  // a new encoder has new textures
                    if (live_) {
                        lstrcpynA(live_->encoder, enc.name().c_str(), sizeof live_->encoder);
                        live_->outW = w;
                        live_->outH = h;
                        live_->outFps = s_.fps;
                        live_->outMbps = s_.bitrate() / 1'000'000;
                    }
                    key = true;
                    rect = {0, 0, 0, 0};
                    k = tick(now100()) + 1;  // opening takes a moment; do not count it as lost frames
                    setProblem(L"");
                }
                if (!EqualRect(&r, &rect) || cropW != texW || cropH != texH) {
                    conv.crop(r, texW, texH);
                    rect = r;
                    cropW = texW;
                    cropH = texH;
                }
                Frame f = enc.blank();
                ComPtr<ID3D11RenderTargetView> y, uv;
                if (!f || !conv.views((ID3D11Texture2D*)f->data[0], y, uv)) {
                    setProblem(L"La placa de video no pudo preparar la imagen.");
                    break;
                }
                if (int v = layersVersion_; v != layersSeen) {
                    layersSeen = v;
                    std::vector<Layer> next;
                    std::lock_guard<std::mutex> l(m_);
                    for (auto& s : layers_) {
                        Layer n;
                        for (auto& o : layers) if (o.id == s.id) n = o;
                        n.id = s.id;
                        n.x = s.x;
                        n.y = s.y;
                        n.w = s.w;
                        n.opacity = s.opacity;
                        if (conv.load(n)) next.push_back(n);
                    }
                    layers = std::move(next);
                }
                conv.draw(view.Get(), y.Get(), uv.Get(), layers);
                // Only while the window is open and in sight: while you play, this costs nothing.
                if (live_ && began > showAt && live_->watched()) {
                    showAt = began + kSecond / 32;
                    conv.preview(view.Get(), live_);
                }
                screen.ctx->Flush();
                last = std::move(f);
                fresh++;
            } else same++;

            if (last) {
                if (!enc.send(last.get(), k, base, key, keep_)) {
                    enc.close();  // it is opened again on the next picture
                    last.reset();
                    if (++failures > 5) WaitForSingleObject(wake_, 1000);
                } else key = false;
            }

            if (began > sayAt) {
                sayAt = began + kSecond / 5;
                say(Live::Recording);
            }
            int64_t end = now100(), spent = end - began;
            busy += spent;
            busyMax = std::max(busyMax, spent);
            k++;
            int64_t due = tick(end);
            if (due > k) {
                late += due - k;
                k = due;
            }
            if (end > report) {
                PROCESS_MEMORY_COUNTERS mc{};
                GetProcessMemoryInfo(GetCurrentProcess(), &mc, sizeof mc);
                int64_t n = std::max<int64_t>(1, fresh + same);
                logLine("last minute: %lld new frames, %lld repeated, %lld late, %.2f ms per frame (worst %.1f), CPU %.2f%%, RAM %d MB, video in memory %d MB",
                        (long long)fresh, (long long)same, (long long)late, busy / 1e4 / n, busyMax / 1e4, usage.percent(), (int)(mc.WorkingSetSize >> 20), (int)(out_->bytes() >> 20));
                fresh = same = late = busy = busyMax = 0;
                report = end + 60 * kSecond;
            }
        }
        last.reset();
        enc.close();
        window.close();
        screen.close();
    }
    if (mm) AvRevertMmThreadCharacteristics(mm);
    CoUninitialize();
}

// ---------------------------------------------------------------- for the blur

struct FrameEncoder::Impl {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    Converter conv;
    Encoder enc;
    int64_t base = 0;
};

FrameEncoder::FrameEncoder() : p_(new Impl) {}
FrameEncoder::~FrameEncoder() = default;

bool FrameEncoder::open(ID3D11Device* dev, int w, int h, int fps, int bitrate, VideoBuffer* out) {
    p_->dev = dev;
    dev->GetImmediateContext(&p_->ctx);
    UINT vendor = 0;
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> a;
    DXGI_ADAPTER_DESC d{};
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)dx.GetAddressOf())) && SUCCEEDED(dx->GetAdapter(&a)) && SUCCEEDED(a->GetDesc(&d))) vendor = d.VendorId;
    EncodeOptions o;  // the blur always comes out as H.264, which everything plays
    o.bitrate = bitrate;
    if (!p_->conv.init(dev) || !p_->enc.open(dev, vendor, w, h, fps, o, out)) return false;
    p_->conv.size(w, h);
    p_->conv.crop({0, 0, w, h}, w, h);
    p_->base = 0;
    return true;
}

bool FrameEncoder::push(ID3D11ShaderResourceView* rgb, int64_t index) {
    Frame f = p_->enc.blank();
    ComPtr<ID3D11RenderTargetView> y, uv;
    if (!f || !p_->conv.views((ID3D11Texture2D*)f->data[0], y, uv)) return false;
    p_->conv.draw(rgb, y.Get(), uv.Get());
    p_->ctx->Flush();
    return p_->enc.send(f.get(), index, p_->base, index == 0, INT64_MAX / 4);
}

void FrameEncoder::finish() { p_->enc.flush(p_->base, INT64_MAX / 4); }
std::string FrameEncoder::name() const { return p_->enc.name(); }

// ---------------------------------------------------------------- tests

void testPicture(VideoBuffer& out, int fps, int seconds, int64_t keep, const std::atomic<bool>* halt) {
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    AVCodecContext* c = avcodec_alloc_context3(codec);
    c->width = 640;
    c->height = 360;
    c->time_base = {1, fps};
    c->framerate = {fps, 1};
    c->pix_fmt = AV_PIX_FMT_YUV420P;
    c->bit_rate = 4'000'000;
    c->gop_size = fps / 2;
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(c, codec, nullptr) < 0) return;
    auto vf = std::make_shared<VideoFormat>();
    vf->par = avcodec_parameters_alloc();
    avcodec_parameters_from_context(vf->par, c);
    vf->fps = fps;
    out.reset(vf);
    Pacer pacer;
    int64_t base = now100();
    for (int64_t k = 0; k < (int64_t)seconds * fps && !(halt && *halt); k++) {
        int64_t t = base + k * kSecond / fps;
        pacer.until(t, nullptr);
        Frame f(av_frame_alloc());
        f->format = c->pix_fmt;
        f->width = c->width;
        f->height = c->height;
        av_frame_get_buffer(f.get(), 0);
        bool flash = t % kSecond < kSecond / 10;  // white during the first 100 ms of every second of the shared clock
        memset(f->data[0], flash ? 235 : 40, (size_t)f->linesize[0] * c->height);
        for (int y = 0; y < 40; y++) memset(f->data[0] + (y + 160) * f->linesize[0] + (k * 4) % 600, 180, 40);
        memset(f->data[1], 128, (size_t)f->linesize[1] * c->height / 2);
        memset(f->data[2], 128, (size_t)f->linesize[2] * c->height / 2);
        f->pts = k;
        avcodec_send_frame(c, f.get());
        for (;;) {
            std::shared_ptr<AVPacket> p(av_packet_alloc(), [](AVPacket* x) { av_packet_free(&x); });
            if (avcodec_receive_packet(c, p.get()) < 0) break;
            out.push({p, base + p->pts * kSecond / fps, (p->flags & AV_PKT_FLAG_KEY) != 0}, keep);
        }
    }
    avcodec_free_context(&c);
}

bool testConversion() {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) return logLine("test: no D3D11 device %08lx", (unsigned long)hr), false;
    Converter conv;
    if (!conv.init(dev.Get())) return false;
    // Four colour bars inside a black border; the crop must remove the border.
    const int W = 320, H = 180, B = 20;
    const uint8_t bars[4][4] = {{0, 0, 255, 255}, {0, 255, 0, 255}, {255, 0, 0, 255}, {255, 255, 255, 255}};  // BGRA
    std::vector<uint8_t> px((W + 2 * B) * (H + 2 * B) * 4, 0);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) memcpy(&px[((y + B) * (W + 2 * B) + x + B) * 4], bars[x * 4 / W], 4);
    D3D11_TEXTURE2D_DESC d{};
    d.Width = W + 2 * B;
    d.Height = H + 2 * B;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{px.data(), (UINT)d.Width * 4, 0};
    ComPtr<ID3D11Texture2D> src;
    ComPtr<ID3D11ShaderResourceView> srv;
    dev->CreateTexture2D(&d, &init, &src);
    dev->CreateShaderResourceView(src.Get(), nullptr, &srv);
    const int w = 160, h = 90;
    auto plane = [&](DXGI_FORMAT f, int pw, int ph, ComPtr<ID3D11Texture2D>& t, ComPtr<ID3D11RenderTargetView>& v) {
        D3D11_TEXTURE2D_DESC p = d;
        p.Width = pw;
        p.Height = ph;
        p.Format = f;
        p.BindFlags = D3D11_BIND_RENDER_TARGET;
        return SUCCEEDED(dev->CreateTexture2D(&p, nullptr, &t)) && SUCCEEDED(dev->CreateRenderTargetView(t.Get(), nullptr, &v));
    };
    ComPtr<ID3D11Texture2D> ty, tc;
    ComPtr<ID3D11RenderTargetView> vy, vc;
    if (!plane(DXGI_FORMAT_R8_UNORM, w, h, ty, vy) || !plane(DXGI_FORMAT_R8G8_UNORM, w / 2, h / 2, tc, vc)) return logLine("test: no render targets"), false;
    conv.size(w, h);
    conv.crop({B, B, B + W, B + H}, d.Width, d.Height);
    conv.draw(srv.Get(), vy.Get(), vc.Get());
    auto read = [&](ID3D11Texture2D* t, int x, int y, int bytes, uint8_t* o) {
        D3D11_TEXTURE2D_DESC s;
        t->GetDesc(&s);
        s.BindFlags = 0;
        s.Usage = D3D11_USAGE_STAGING;
        s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st;
        dev->CreateTexture2D(&s, nullptr, &st);
        ctx->CopyResource(st.Get(), t);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
        memcpy(o, (uint8_t*)m.pData + y * m.RowPitch + x * bytes, bytes);
        ctx->Unmap(st.Get(), 0);
    };
    // Reference values for BT.709 limited range: red, green, blue, white.
    const int want[4][3] = {{63, 102, 240}, {173, 42, 26}, {32, 240, 118}, {235, 128, 128}};
    bool ok = true;
    for (int i = 0; i < 4; i++) {
        uint8_t y = 0, c[2] = {};
        read(ty.Get(), w * (2 * i + 1) / 8, h / 2, 1, &y);
        read(tc.Get(), w / 2 * (2 * i + 1) / 8, h / 4, 2, c);
        bool good = abs(y - want[i][0]) <= 2 && abs(c[0] - want[i][1]) <= 2 && abs(c[1] - want[i][2]) <= 2;
        logLine("test colour %d: Y %d Cb %d Cr %d, expected %d %d %d %s", i, y, c[0], c[1], want[i][0], want[i][1], want[i][2], good ? "ok" : "WRONG");
        ok = ok && good;
    }
    uint8_t corner = 0;
    read(ty.Get(), 0, 0, 1, &corner);
    if (abs(corner - want[0][0]) > 2) ok = false, logLine("test crop: corner is %d, WRONG", corner);
    ComPtr<ID3D11Texture2D> nv;
    D3D11_TEXTURE2D_DESC n = d;
    n.Width = w;
    n.Height = h;
    n.Format = DXGI_FORMAT_NV12;
    n.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11RenderTargetView> a, b;
    bool nv12 = SUCCEEDED(dev->CreateTexture2D(&n, nullptr, &nv)) && conv.views(nv.Get(), a, b);
    logLine("test: NV12 render target %s on this device", nv12 ? "works" : "not available");
#ifdef KILLCAM_TEST
    nv12 = false;
#endif
    if (nv12) {  // the same picture again, now into the two planes of one texture, as in a real recording
        conv.draw(srv.Get(), a.Get(), b.Get());
        D3D11_TEXTURE2D_DESC sd = n;
        sd.BindFlags = 0;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> st;
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &st)) && (ctx->CopyResource(st.Get(), nv.Get()), SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))) {
            auto* p = (const uint8_t*)m.pData;
            for (int i = 0; i < 4; i++) {
                int x = w * (2 * i + 1) / 8;
                int gy = p[h / 4 * m.RowPitch + x];
                const uint8_t* g = p + (size_t)m.RowPitch * h + h / 4 * m.RowPitch + (x & ~1);
                bool good = abs(gy - want[i][0]) <= 2 && abs(g[0] - want[i][1]) <= 2 && abs(g[1] - want[i][2]) <= 2;
                logLine("test NV12 colour %d: Y %d Cb %d Cr %d %s", i, gy, g[0], g[1], good ? "ok" : "WRONG");
                ok = ok && good;
            }
            ctx->Unmap(st.Get(), 0);
        }
    }
    return ok;
}
