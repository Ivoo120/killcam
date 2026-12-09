// Reading clips back: details, thumbnails, playback and cutting.
#pragma once
#include "common.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

struct FrameDelete { void operator()(AVFrame* f) const { av_frame_free(&f); } };
using FramePtr = std::unique_ptr<AVFrame, FrameDelete>;

struct MediaTrack {
    int stream;
    std::string name;  // "Juego", "Discord", "Micrófono", or whatever another program wrote
};

struct MediaInfo {
    bool ok = false;
    double duration = 0, fps = 0;
    int width = 0, height = 0;
    std::vector<MediaTrack> audio;
    int mixStream = -1;        // the track with everything together, when the file has one
    bool blurred = false;      // made by the blur
    bool hevc = false;         // H.265 rather than H.264
    std::vector<double> keys;  // where a cut can begin without compressing again
};
MediaInfo readInfo(const std::wstring& path);

struct Picture {
    int width = 0, height = 0;
    std::vector<uint32_t> bgra;
};

class VideoReader {
public:
    ~VideoReader() { close(); }
    bool open(const std::wstring& path, int threads);
    void close();
    bool seek(double t);              // the next picture is the key frame at or before t
    FramePtr next(double* time);      // nullptr at the end
    bool isOpen() const { return fc_ != nullptr; }

private:
    AVFormatContext* fc_ = nullptr;
    AVCodecContext* c_ = nullptr;
    AVPacket* p_ = nullptr;
    int stream_ = -1;
    bool draining_ = false;
};

// Fills w x h from the middle of the frame, averaging so small pictures stay clean.
Picture shrink(const AVFrame* f, int w, int h);
Picture grabPicture(const std::wstring& path, double t, int w, int h);

// All the sound of one track, 48 kHz stereo.
std::vector<int16_t> decodeTrack(const std::wstring& path, int stream, const std::atomic<bool>& stop);

// Copies [from, to] without compressing again. Empty string on success.
std::string cutClip(const std::wstring& in, const std::wstring& out, double from, double to);

// Plays one clip. One clock drives both the pictures and the sound, so a missing sound card never freezes the video.
class Player {
public:
    ~Player() { close(); }
    bool open(const std::wstring& path, const MediaInfo& info, bool withSound);
    void close();
    bool isOpen() const { return open_; }

    void play(bool on);
    bool playing() const { return playing_; }
    void seek(double t);
    double position();
    void setTrack(int i, bool on) { if (i < 8) mix_[i] = on; }
    bool trackOn(int i) const { return i < 8 && mix_[i]; }

    // The picture for this moment, or nullptr if the one already shown is still right.
    FramePtr picture();
    // Loudness of a track between two moments, 0 to 1. Negative while it is still being read.
    float level(int track, double from, double to);
    bool soundReady() const { return soundReady_; }

private:
    void videoLoop();
    void soundLoop();
    void anchor(double t);

    std::wstring path_;
    MediaInfo info_;
    bool open_ = false;
    std::atomic<bool> stop_{false}, playing_{false}, soundReady_{false}, soundWorks_{false};
    std::atomic<bool> mix_[8];

    std::mutex m_;
    std::condition_variable cv_;
    struct Shot { FramePtr f; double t; int serial; };
    std::deque<Shot> shots_;
    double seekTo_ = 0;
    int serial_ = 0, shown_ = -1;      // each seek starts a new series; pictures of older ones are thrown away
    bool seekPending_ = false, ended_ = false;

    double base_ = 0;                  // position at baseTime_
    int64_t baseTime_ = 0;
    int soundSerial_ = 0;

    std::vector<std::vector<int16_t>> pcm_;
    std::vector<std::vector<float>> peaks_;  // one value every 10 ms
    HANDLE wake_ = nullptr;
    std::thread video_, sound_;
};
