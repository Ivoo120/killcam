// Screen capture and compression. One thread, all work done by the graphics card.
#pragma once
#include "buffer.h"
#include "live.h"

#include <string>
#include <thread>

// How to compress: from the settings for recording, fixed for the blur.
struct EncodeOptions {
    int bitrate = 20'000'000;  // bits per second; with constant quality, the ceiling
    int rate = 0;              // 0 VBR, 1 CBR, 2 constant quality
    int cq = 21;
    int preset = 1;            // 0 fastest, 1 balanced, 2 best
    int codec = 0;             // 0 H.264, 1 H.265
    int encoder = 0;           // 0 automatic, 1 NVIDIA, 2 AMD, 3 Windows
};
EncodeOptions encodeOptions(const Settings& s);

struct Target {
    HWND window = nullptr;       // the game, or nullptr to record a whole screen (test clip)
    DWORD pid = 0;
    HMONITOR monitor = nullptr;  // used when there is no window
    std::wstring name;           // folder and file name of its clips
    std::wstring exe;
    int source = 0;              // which source asked for it
};

class Recorder {
public:
    ~Recorder() { stop(); }
    void start(const Target& t, const Settings& s, VideoBuffer* out, Live* live);
    void setLayers(const std::vector<Source>& sources);  // pictures and texts on top of the game; can change at any moment
    void stop();
    bool running() const { return thread_.joinable(); }
    void keepSeconds(int s) { keep_ = (s + 2) * kSecond; }
    // Empty while everything is fine; otherwise what went wrong, ready to show.
    std::wstring problem();

private:
    void run();
    void setProblem(const std::wstring& p);
    void say(int state);
    Live* live_ = nullptr;
    std::vector<Source> layers_;
    std::atomic<int> layersVersion_{0};
    Target target_;
    Settings s_;
    VideoBuffer* out_ = nullptr;
    std::atomic<int64_t> keep_{32 * kSecond};
    std::atomic<bool> stop_{false};
    HANDLE wake_ = nullptr;
    std::thread thread_;
    std::mutex m_;
    std::wstring problem_;
};

struct ID3D11Device;
struct ID3D11ShaderResourceView;

// Compresses pictures that are already on the graphics card, with the same encoders as the recorder.
class FrameEncoder {
public:
    FrameEncoder();
    ~FrameEncoder();
    bool open(ID3D11Device* dev, int w, int h, int fps, int bitrate, VideoBuffer* out);
    bool push(ID3D11ShaderResourceView* rgb, int64_t index);  // any texture with colour in .rgb
    void finish();                                            // what the encoder still holds comes out
    std::string name() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// Checks colour conversion and compression on whatever graphics device is present. Used by the automated tests.
bool testConversion();
// Feeds `seconds` of a generated picture through the real buffer, in real time. The picture flashes once per second.
void testPicture(VideoBuffer& out, int fps, int seconds, int64_t keep, const std::atomic<bool>* halt);
