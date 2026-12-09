// Records one window by itself, the way OBS and Discord do, even while something else is in front of it.
// Only used while the game is covered: in front, the screen copy is cheaper.
#pragma once
#include "common.h"

#include <d3d11.h>
#include <wrl/client.h>

class WindowCapture {
public:
    ~WindowCapture() { close(); }
    // False where Windows cannot do it, or would draw its yellow frame around the game (Windows 10).
    bool open(ID3D11Device* dev, HWND w);
    void close();
    bool isOpen() const { return pool_ != nullptr; }
    enum Result { New, Same, Lost };
    // view: the whole window. client: the part without its frame, in pixels of that picture.
    Result grab(Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& view, RECT& client, int& w, int& h);

private:
    Microsoft::WRL::ComPtr<ID3D11Device> dev_;
    Microsoft::WRL::ComPtr<IUnknown> device_, item_, pool_, session_;  // Windows Runtime objects, used through wgc.cpp
    Microsoft::WRL::ComPtr<ID3D11Texture2D> copy_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view_;
    HWND window_ = nullptr;
    int w_ = 0, h_ = 0;
};
