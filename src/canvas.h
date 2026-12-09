// Drawing for the window: shapes, text, icons, thumbnails and the current video picture.
#pragma once
#include "media.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include "icons.inc"

using Microsoft::WRL::ComPtr;

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool has(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    Box in(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
    Box in(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    operator D2D1_RECT_F() const { return {x, y, x + w, y + h}; }
};

struct Style {
    float size = 14;
    int weight = 400;
    uint32_t color = 0xF2F2F2;
    int align = 0;          // 0 left, 1 centre, 2 right
    bool wrap = false;
    float tight = 0;        // letter spacing, in ems
    bool title = false;     // in the wide face of the titles
};

// Colours already multiplied by their transparency. Empty if the file cannot be read.
Picture readImage(const std::wstring& path, int longest);
Picture programIcon(const std::wstring& path);

class Canvas {
public:
    bool init(HWND w);
    void resize();
    float scale() const { return dpi_ / 96.f; }
    float width() const { return w_ / scale(); }
    float height() const { return h_ / scale(); }

    void begin(uint32_t color);
    bool end();  // false if the graphics card was reset and everything must be loaded again
    void clip(const Box& b);
    void unclip();
    void fade(float alpha) { fade_ = alpha; }                  // multiplies the opacity of everything drawn after it
    void move(float dx, float dy);  // shifts everything drawn after it

    void fill(const Box& b, uint32_t color, float radius = 0, float alpha = 1);
    void frame(const Box& b, uint32_t color, float radius, float width, float alpha = 1);
    void line(float x0, float y0, float x1, float y1, uint32_t color, float width, float alpha = 1);
    void circle(float x, float y, float r, uint32_t color, float alpha = 1);
    // Angles in turns, clockwise from the top: arc(.., 0, .25) is the quarter from 12 to 3.
    void arc(float x, float y, float r, float from, float turn, uint32_t color, float width, float alpha = 1);
    void icon(Icon i, float x, float y, float size, uint32_t color, float stroke = 1.7f, bool solid = false);
    // The logo. drawn 0..1 traces it; spin turns it (in turns); piece 0..1 moves its last quarter into the middle (-1: as drawn says).
    void mark(float x, float y, float size, float alpha = 1, float drawn = 1, float spin = 0, float piece = -1);
    void dashed(const Box& b, uint32_t color, float radius);
    float text(const std::wstring& s, const Box& b, const Style& st);  // centred vertically; returns the width used
    float measure(const std::wstring& s, const Style& st);

    ComPtr<ID2D1Bitmap> bitmap(const Picture& p, bool seeThrough = false);
    void refresh(ComPtr<ID2D1Bitmap>& b, const uint32_t* px, int w, int h);  // new pixels in the same picture
    Picture words(const std::wstring& s);  // white letters with a soft shadow, ready to go on a video
    void image(ID2D1Bitmap* b, const Box& to, float radius, float alpha = 1);
    void image(ID2D1Bitmap* b, const Box& to, const Box& from);

    void setVideo(const AVFrame* f, float wDip, float hDip);  // call before begin()
    void video(const Box& to, float radius);
    bool hasVideo() const { return videoReady_; }
    void dropVideo() { videoReady_ = false; }
    HFONT gdiFont(float size, int weight);

private:
    bool device();
    bool target();
    void fonts();
    ID2D1SolidColorBrush* brush(uint32_t color, float alpha);
    IDWriteTextFormat* format(const Style& st);
    ComPtr<IDWriteTextLayout> layout(const std::wstring& s, const Style& st, float w, float h);

    HWND wnd_ = nullptr;
    float dpi_ = 96;
    int w_ = 1, h_ = 1;
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGISwapChain> swap_;
    ComPtr<ID2D1Factory1> d2_;
    ComPtr<ID2D1Device> d2dev_;
    ComPtr<ID2D1DeviceContext> g_;
    ComPtr<ID2D1Bitmap1> back_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> round_;
    ComPtr<ID2D1PathGeometry> icons_[ICount];
    ComPtr<IDWriteFactory> dw_;
    ComPtr<IDWriteFontCollection> fonts_;
    std::wstring family_ = L"Segoe UI";
    std::map<int, ComPtr<IDWriteTextFormat>> formats_;
    bool titles_ = false;

    ComPtr<ID3D11Texture2D> plane_[3], vid_;
    ComPtr<ID3D11ShaderResourceView> planeView_[3];
    ComPtr<ID3D11RenderTargetView> vidTarget_;
    ComPtr<ID2D1Bitmap1> vidBitmap_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11SamplerState> smp_;
    ComPtr<ID3D11Buffer> cb_;
    int srcW_ = 0, srcH_ = 0, vidW_ = 0, vidH_ = 0;
    bool videoReady_ = false;
    float fade_ = 1;
};
