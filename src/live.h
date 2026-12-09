// What the recorder tells the window while it is open: state, sound levels and a small live picture.
#pragma once
#include "common.h"

constexpr int kPreviewW = 960, kPreviewH = 540;

struct Live {
    enum State : int { Waiting, Recording, Hidden, Problem, Paused, Testing };
    uint32_t version;
    volatile LONG64 wanted;        // the window writes here until when it wants picture and levels
    volatile LONG state, source;   // source: which one is being recorded
    volatile LONG kept;            // milliseconds that a clip would have right now
    wchar_t name[64], problem[200];
    struct Level {
        volatile LONG id;
        volatile float peak;
        volatile LONG64 time;
    } level[kMaxSounds];
    volatile LONG shot;            // counts pictures; pixels[shot & 1] is the finished one
    int w[2], h[2];
    uint32_t pixels[2][kPreviewW * kPreviewH];
    char encoder[48];              // what is compressing right now, "hevc_nvenc", and at what size
    volatile LONG outW, outH, outFps, outMbps;

    bool watched() const { return wanted > now100(); }
};
constexpr uint32_t kLiveVersion = 4;

Live* createLive();  // recorder
Live* openLive();    // window; nullptr while the recorder is closed
void closeLive(Live* l);
