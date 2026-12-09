#include "wgc.h"

#include <dwmapi.h>
#include <inspectable.h>
#include <roapi.h>
#include <winstring.h>

using Microsoft::WRL::ComPtr;

// These headers do not describe the capture classes, so the parts used here are written out. Same order as Windows.
namespace wgcabi {

struct Size32 { int32_t w, h; };

struct ItemInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateForWindow(HWND window, REFIID riid, void** result) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateForMonitor(HMONITOR monitor, REFIID riid, void** result) = 0;
};
struct Item : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_DisplayName(HSTRING* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(Size32* v) = 0;
};
struct Frame : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Surface(IInspectable** v) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SystemRelativeTime(int64_t* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ContentSize(Size32* v) = 0;
};
struct Session : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE StartCapture() = 0;
};
struct Session2 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_IsCursorCaptureEnabled(boolean* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_IsCursorCaptureEnabled(boolean v) = 0;
};
struct Session3 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_IsBorderRequired(boolean* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_IsBorderRequired(boolean v) = 0;
};
struct Pool : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Recreate(IInspectable* device, int32_t format, int32_t buffers, Size32 size) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryGetNextFrame(Frame** frame) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_FrameArrived(IUnknown* handler, int64_t* token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_FrameArrived(int64_t token) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateCaptureSession(Item* item, Session** session) = 0;
};
struct PoolStatics2 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE CreateFreeThreaded(IInspectable* device, int32_t format, int32_t buffers, Size32 size, Pool** pool) = 0;
};
struct Closable : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};
struct DxgiAccess : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID riid, void** p) = 0;
};

}  // namespace wgcabi

__CRT_UUID_DECL(wgcabi::ItemInterop, 0x3628E81B, 0x3CAC, 0x4C60, 0xB7, 0xF4, 0x23, 0xCE, 0x0E, 0x0C, 0x33, 0x56)
__CRT_UUID_DECL(wgcabi::Item, 0x79C3F95B, 0x31F7, 0x4EC2, 0xA4, 0x64, 0x63, 0x2E, 0xF5, 0xD3, 0x07, 0x60)
__CRT_UUID_DECL(wgcabi::Frame, 0xFA50C623, 0x38DA, 0x4B32, 0xAC, 0xF3, 0xFA, 0x97, 0x34, 0xAD, 0x80, 0x0E)
__CRT_UUID_DECL(wgcabi::Session, 0x814E42A9, 0xF70F, 0x4AD7, 0x93, 0x9B, 0xFD, 0xDC, 0xC6, 0xEB, 0x88, 0x0D)
__CRT_UUID_DECL(wgcabi::Session2, 0x2C39AE40, 0x7D2E, 0x5044, 0x80, 0x4E, 0x8B, 0x67, 0x99, 0xD4, 0xCF, 0x9E)
__CRT_UUID_DECL(wgcabi::Session3, 0xF2CDD966, 0x22AE, 0x5EA1, 0x95, 0x96, 0x3A, 0x28, 0x93, 0x44, 0xC3, 0xBE)
__CRT_UUID_DECL(wgcabi::Pool, 0x24EB6D22, 0x1975, 0x422E, 0x82, 0xE7, 0x78, 0x0D, 0xBD, 0x8D, 0xDF, 0x24)
__CRT_UUID_DECL(wgcabi::PoolStatics2, 0x589B103F, 0x6BBC, 0x5DF5, 0xA9, 0x91, 0x02, 0xE2, 0x8B, 0x3B, 0x66, 0xD5)
__CRT_UUID_DECL(wgcabi::Closable, 0x30D5A829, 0x7FA4, 0x4026, 0x83, 0xBB, 0xD7, 0x5B, 0xAE, 0x4E, 0xA9, 0x9E)
__CRT_UUID_DECL(wgcabi::DxgiAccess, 0xA9B3D012, 0x3DF2, 0x4EE3, 0xB8, 0xD1, 0x86, 0x95, 0xF4, 0x57, 0xD3, 0xC1)

namespace {
using namespace wgcabi;

constexpr int32_t kBgra = 87;
constexpr GUID kDirect3DDevice = {0xa37624ab, 0x8d5f, 0x4650, {0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70}};  // IDirect3DDevice  // DirectXPixelFormat.B8G8R8A8UIntNormalized

template <class T> HRESULT factory(const wchar_t* cls, ComPtr<T>& out) {
    HSTRING s = nullptr;
    HRESULT hr = WindowsCreateString(cls, (UINT32)wcslen(cls), &s);
    if (SUCCEEDED(hr)) hr = RoGetActivationFactory(s, __uuidof(T), (void**)out.GetAddressOf());
    WindowsDeleteString(s);
    return hr;
}

void closeIt(IUnknown* u) {
    ComPtr<Closable> c;
    if (u && SUCCEEDED(u->QueryInterface(__uuidof(Closable), (void**)c.GetAddressOf()))) c->Close();
}

}  // namespace

bool WindowCapture::open(ID3D11Device* dev, HWND w) {
    close();
    static HRESULT said = S_OK;
    auto fail = [&](const char* what, HRESULT hr) {
        if (hr != said) logLine("window capture: %s %08lx", what, (unsigned long)hr);
        said = hr;
        close();
        return false;
    };
    using Make = HRESULT(WINAPI*)(IDXGIDevice*, IInspectable**);
    static auto make = (Make)(void*)GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "CreateDirect3D11DeviceFromDXGIDevice");
    if (!make) return fail("not in this Windows", E_NOTIMPL);
    ComPtr<IDXGIDevice> dx;
    ComPtr<IInspectable> made, device;
    HRESULT hr = dev->QueryInterface(__uuidof(IDXGIDevice), (void**)dx.GetAddressOf());
    if (SUCCEEDED(hr)) hr = make(dx.Get(), &made);
    if (SUCCEEDED(hr)) hr = made->QueryInterface(kDirect3DDevice, (void**)device.GetAddressOf());
    if (FAILED(hr)) return fail("device", hr);
    ComPtr<ItemInterop> interop;
    ComPtr<Item> item;
    if (FAILED(hr = factory(L"Windows.Graphics.Capture.GraphicsCaptureItem", interop))) return fail("not in this Windows", hr);
    if (FAILED(hr = interop->CreateForWindow(w, __uuidof(Item), (void**)item.GetAddressOf()))) return fail("that window", hr);
    Size32 size{};
    item->get_Size(&size);
    ComPtr<PoolStatics2> statics;
    ComPtr<Pool> pool;
    ComPtr<Session> session;
    ComPtr<Session2> s2;
    ComPtr<Session3> s3;
    if (FAILED(hr = factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", statics))) return fail("frame pool", hr);
    if (FAILED(hr = statics->CreateFreeThreaded(device.Get(), kBgra, 2, size, &pool))) return fail("frame pool", hr);
    if (FAILED(hr = pool->CreateCaptureSession(item.Get(), &session))) return fail("session", hr);
    // Without this, Windows 10 paints a yellow frame around the game for as long as it is recorded.
    if (FAILED(hr = session.As(&s3)) || FAILED(hr = s3->put_IsBorderRequired(false))) return fail("frame cannot be hidden", hr);
    if (SUCCEEDED(session.As(&s2))) s2->put_IsCursorCaptureEnabled(false);
    dev_ = dev;
    device_ = device;
    item_ = item;
    pool_ = pool;
    session_ = session;
    window_ = w;
    w_ = size.w;
    h_ = size.h;
    if (FAILED(hr = session->StartCapture())) return fail("start", hr);
    logLine("window capture: on");
    return true;
}

void WindowCapture::close() {
    closeIt(session_.Get());
    closeIt(pool_.Get());
    session_.Reset();
    pool_.Reset();
    item_.Reset();
    device_.Reset();
    copy_.Reset();
    view_.Reset();
}

WindowCapture::Result WindowCapture::grab(ComPtr<ID3D11ShaderResourceView>& view, RECT& client, int& w, int& h) {
    if (!pool_) return Lost;
    auto* pool = (Pool*)pool_.Get();
    ComPtr<Frame> f, next;
    while (SUCCEEDED(pool->TryGetNextFrame(next.ReleaseAndGetAddressOf())) && next) {  // only the newest one matters
        if (f) closeIt(f.Get());
        f = next;
    }
    if (!f) return Same;
    Size32 s{};
    f->get_ContentSize(&s);
    if (s.w < 2 || s.h < 2) {
        closeIt(f.Get());
        return Same;
    }
    if (s.w != w_ || s.h != h_) {  // the window changed size
        closeIt(f.Get());
        w_ = s.w;
        h_ = s.h;
        pool->Recreate((IInspectable*)device_.Get(), kBgra, 2, s);
        return Same;
    }
    ComPtr<IInspectable> surface;
    ComPtr<DxgiAccess> access;
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(f->get_Surface(&surface)) || FAILED(surface.As(&access)) || FAILED(access->GetInterface(__uuidof(ID3D11Texture2D), (void**)tex.GetAddressOf()))) {
        closeIt(f.Get());
        return Same;
    }
    D3D11_TEXTURE2D_DESC d;
    if (copy_) copy_->GetDesc(&d);
    if (!copy_ || (int)d.Width != w_ || (int)d.Height != h_) {
        D3D11_TEXTURE2D_DESC n{};
        n.Width = w_;
        n.Height = h_;
        n.MipLevels = n.ArraySize = n.SampleDesc.Count = 1;
        n.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        n.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&n, nullptr, copy_.ReleaseAndGetAddressOf())) || FAILED(dev_->CreateShaderResourceView(copy_.Get(), nullptr, view_.ReleaseAndGetAddressOf()))) {
            closeIt(f.Get());
            return Lost;
        }
    }
    ComPtr<ID3D11DeviceContext> ctx;
    dev_->GetImmediateContext(&ctx);
    D3D11_BOX box{0, 0, 0, (UINT)w_, (UINT)h_, 1};
    ctx->CopySubresourceRegion(copy_.Get(), 0, 0, 0, 0, tex.Get(), 0, &box);
    closeIt(f.Get());
    // The picture covers the window as Windows draws it; the game is its inside part.
    RECT outer{}, inner{};
    POINT p{0, 0};
    if (FAILED(DwmGetWindowAttribute(window_, DWMWA_EXTENDED_FRAME_BOUNDS, &outer, sizeof outer))) GetWindowRect(window_, &outer);
    GetClientRect(window_, &inner);
    ClientToScreen(window_, &p);
    OffsetRect(&inner, p.x - outer.left, p.y - outer.top);
    RECT all{0, 0, w_, h_};
    if (!IntersectRect(&client, &inner, &all)) client = all;
    view = view_;
    w = w_;
    h = h_;
    return New;
}
