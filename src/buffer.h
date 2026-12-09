// What was just played, kept in RAM: compressed video and raw audio. Nothing touches the disk until a clip is saved.
#pragma once
#include "common.h"

#include <deque>
#include <memory>
#include <mutex>

extern "C" {
#include <libavcodec/avcodec.h>
}

// Everything the MP4 writer needs to know about the running encoder.
struct VideoFormat {
    AVCodecParameters* par = nullptr;
    int fps = 60;
    ~VideoFormat() { avcodec_parameters_free(&par); }
};

struct VideoPacket {
    std::shared_ptr<AVPacket> data;
    int64_t time;  // now100() clock
    bool key;
};

class VideoBuffer {
public:
    void reset(std::shared_ptr<VideoFormat> f);  // a new encoder started: older packets cannot be mixed with it
    void push(VideoPacket p, int64_t keep);
    // Packets in [from, to], starting at the key frame at or before `from`.
    std::vector<VideoPacket> copy(int64_t from, int64_t to, std::shared_ptr<VideoFormat>& f);
    size_t bytes();
    int64_t length();  // how much there is, in time
    int64_t last();    // when the newest picture was taken, or 0

private:
    std::mutex m_;
    std::deque<VideoPacket> q_;
    std::shared_ptr<VideoFormat> f_;
    size_t bytes_ = 0;
};

// 48 kHz stereo, 16 bit. Samples are placed by the time they were heard, so a silent app leaves silence, not a shift.
class AudioBuffer {
public:
    static constexpr int kRate = 48000;
    void resize(int seconds);
    void write(int64_t time, const int16_t* pcm, int frames);  // pcm == nullptr means silence
    std::vector<int16_t> copy(int64_t from, int frames);
    static int64_t toIndex(int64_t time) { return time / kSecond * kRate + time % kSecond * kRate / kSecond; }

private:
    void put(int64_t at, const int16_t* pcm, int64_t frames);
    std::mutex m_;
    std::vector<int16_t> d_;
    int64_t cap_ = 0, end_ = 0, begin_ = 0;
};

// One sound being recorded.
struct Track {
    int id = 0;
    Source::Kind kind = Source::GameSound;
    std::wstring name, what;
    AudioBuffer buf;
    std::atomic<float> gain{1};                  // 0 when it is muted
    std::atomic<bool> everything{false};         // it carries the whole PC, so the other programs are already in it
};
using TrackPtr = std::shared_ptr<Track>;

// A frozen copy of the last seconds. Once taken, recording can go on (or stop) without affecting it.
struct Clip {
    std::vector<VideoPacket> video;
    std::shared_ptr<VideoFormat> format;
    struct Sound {
        std::string name;
        std::vector<int16_t> pcm;
        bool inMix;
    };
    std::vector<Sound> sounds;
    std::vector<int16_t> mix;  // the track with everything; made from `sounds` when empty
    std::string note;          // written into the file, for example "killcam blur 60"
    int audioKbps = 192;       // each track; the one with everything gets the same
};
Clip copyClip(VideoBuffer& video, const std::vector<TrackPtr>& tracks, int64_t from, int64_t to);

// Writes an MP4: video as it was compressed, then the mixed track, then one track per source.
// Returns an empty string on success, or the reason in plain words.
std::string writeClip(const std::wstring& path, const Clip& clip);
