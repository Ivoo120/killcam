// Sound capture: each source on its own thread, into its own track.
#pragma once
#include "live.h"
#include "buffer.h"

#include <thread>

class AudioCapture {
public:
    ~AudioCapture() { stop(); }
    // gamePid == 0 means there is no game: its track gets everything the PC plays.
    // With `levelsOnly` nothing is recorded; it only feeds the meters of the open window.
    void start(DWORD gamePid, std::vector<TrackPtr> tracks, int seconds, Live* live, bool levelsOnly);
    void stop();
    bool running() const { return wake_ != nullptr; }
    bool levelsOnly() const { return levelsOnly_; }
    const std::vector<TrackPtr>& tracks() const { return tracks_; }
    void nudge();  // something was muted or heard again: do not wait to notice

private:
    void loop(int index);
    DWORD gamePid_ = 0;
    bool levelsOnly_ = false;
    Live* live_ = nullptr;
    std::vector<TrackPtr> tracks_;
    std::atomic<bool> stop_{false};
    HANDLE wake_ = nullptr;      // set once, to stop
    std::vector<HANDLE> poke_;   // one per track
    std::vector<std::thread> threads_;
};

struct SoundChoice {
    std::wstring what, name;  // as in Source
    bool headphones = false;  // outputs: worn, not on the desk
};
std::vector<SoundChoice> listMics();
std::vector<SoundChoice> listOutputs();
// The name of the device itself, "HyperX QuadCast S" rather than "Micrófono". An empty id means the one Windows uses now.
std::wstring deviceName(bool capture, const std::wstring& id);
// What a sound is called on screen and in the clip: the device for microphones and outputs, unless the user renamed it.
std::wstring soundLabel(const Source& s);
std::vector<SoundChoice> listSoundApps();  // programs that have sound open right now

// "Probar micrófono": records three seconds and plays them back, so you hear yourself as the clip will.
struct MicTest {
    enum Phase { Idle, Listening, Playing, Done, Failed };
    std::atomic<int> phase{Idle};
    std::atomic<float> level{0}, done{0};  // done: 0 to 1 through the current phase
    std::atomic<bool> stop{false};
};
void testMic(const std::wstring& id, MicTest* t);
