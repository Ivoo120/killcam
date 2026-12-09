// Only for automated tests (-DKILLCAM_TEST). Wine has no screen duplication, so this copies the desktop with GDI instead.
class GdiDuplication : public IDXGIOutputDuplication {
public:
    GdiDuplication(ID3D11Device* d, RECT r) : dev_(d), r_(r) {
        d->GetImmediateContext(&ctx_);
        w_ = r.right - r.left;
        h_ = r.bottom - r.top;
        dc_ = CreateCompatibleDC(nullptr);
        BITMAPINFO b{};
        b.bmiHeader.biSize = sizeof b.bmiHeader;
        b.bmiHeader.biWidth = w_;
        b.bmiHeader.biHeight = -h_;
        b.bmiHeader.biPlanes = 1;
        b.bmiHeader.biBitCount = 32;
        bmp_ = CreateDIBSection(dc_, &b, DIB_RGB_COLORS, &px_, nullptr, 0);
        SelectObject(dc_, bmp_);
        D3D11_TEXTURE2D_DESC t{};
        t.Width = w_;
        t.Height = h_;
        t.MipLevels = t.ArraySize = t.SampleDesc.Count = 1;
        t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d->CreateTexture2D(&t, nullptr, &tex_);
    }
    STDMETHODIMP QueryInterface(REFIID, void** o) override { *o = nullptr; return E_NOINTERFACE; }
    STDMETHODIMP_(ULONG) AddRef() override { return ++n_; }
    STDMETHODIMP_(ULONG) Release() override { ULONG n = --n_; if (!n) delete this; return n; }
    STDMETHODIMP SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    STDMETHODIMP SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    STDMETHODIMP GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    STDMETHODIMP GetParent(REFIID, void**) override { return E_NOTIMPL; }
    STDMETHODIMP_(void) GetDesc(DXGI_OUTDUPL_DESC* d) override {
        *d = {};
        d->ModeDesc.Width = w_;
        d->ModeDesc.Height = h_;
        d->ModeDesc.RefreshRate = {60, 1};
        d->Rotation = DXGI_MODE_ROTATION_IDENTITY;
    }
    STDMETHODIMP AcquireNextFrame(UINT, DXGI_OUTDUPL_FRAME_INFO* i, IDXGIResource** r) override {
        if (held_) return DXGI_ERROR_INVALID_CALL;
        static int losses = GetEnvironmentVariableW(L"KILLCAM_LOSE", nullptr, 0) ? 1 : 0;
        if (losses && ++frames_ == 200) { losses = 0; return DXGI_ERROR_ACCESS_LOST; }  // as when a game changes resolution
        HDC s = GetDC(nullptr);
        BitBlt(dc_, 0, 0, w_, h_, s, r_.left, r_.top, SRCCOPY);
        ReleaseDC(nullptr, s);
        ctx_->UpdateSubresource(tex_.Get(), 0, nullptr, px_, w_ * 4, 0);
        i->LastPresentTime.QuadPart = 1;
        held_ = true;
        return tex_.Get()->QueryInterface(__uuidof(IDXGIResource), (void**)r);
    }
    STDMETHODIMP GetFrameDirtyRects(UINT, RECT*, UINT*) override { return E_NOTIMPL; }
    STDMETHODIMP GetFrameMoveRects(UINT, DXGI_OUTDUPL_MOVE_RECT*, UINT*) override { return E_NOTIMPL; }
    STDMETHODIMP GetFramePointerShape(UINT, void*, UINT*, DXGI_OUTDUPL_POINTER_SHAPE_INFO*) override { return E_NOTIMPL; }
    STDMETHODIMP MapDesktopSurface(DXGI_MAPPED_RECT*) override { return E_NOTIMPL; }
    STDMETHODIMP UnMapDesktopSurface() override { return E_NOTIMPL; }
    STDMETHODIMP ReleaseFrame() override { if (!held_) return DXGI_ERROR_INVALID_CALL; held_ = false; return S_OK; }

private:
    virtual ~GdiDuplication() { DeleteDC(dc_); DeleteObject(bmp_); }
    std::atomic<ULONG> n_{1};
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11Texture2D> tex_;
    RECT r_;
    int w_, h_, frames_ = 0;
    HDC dc_;
    HBITMAP bmp_;
    void* px_ = nullptr;
    bool held_ = false;
};
