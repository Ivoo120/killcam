#include "media.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kRate = 48000;

std::string avText(int r) {
    char e[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(r, e, sizeof e);
    return e;
}

struct Input {
    AVFormatContext* f = nullptr;
    int video = -1;
    explicit Input(const std::wstring& path) {
        // Our files carry every detail in the header. Only foreign ones need a closer look.
        if (avformat_open_input(&f, narrow(path).c_str(), nullptr, nullptr) < 0) {
            f = nullptr;
            return;
        }
        video = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (video < 0 || !f->streams[video]->codecpar->width || f->duration <= 0) {
            avformat_find_stream_info(f, nullptr);
            video = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        }
    }
    ~Input() { avformat_close_input(&f); }
    operator bool() const { return f && video >= 0; }
};

AVCodecContext* decoder(AVStream* s, int threads) {
    const AVCodec* codec = avcodec_find_decoder(s->codecpar->codec_id);
    if (!codec) return nullptr;
    AVCodecContext* c = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(c, s->codecpar);
    c->pkt_timebase = s->time_base;
    c->thread_count = threads;
    if (avcodec_open2(c, codec, nullptr) < 0) avcodec_free_context(&c);
    return c;
}

double startOf(const AVStream* s) { return s->start_time == AV_NOPTS_VALUE ? 0 : s->start_time * av_q2d(s->time_base); }

}  // namespace

MediaInfo readInfo(const std::wstring& path) {
    MediaInfo m;
    Input in(path);
    if (!in) return m;
    AVStream* v = in.f->streams[in.video];
    m.ok = avcodec_find_decoder(v->codecpar->codec_id) != nullptr;
    m.width = v->codecpar->width;
    m.height = v->codecpar->height;
    m.hevc = v->codecpar->codec_id == AV_CODEC_ID_HEVC;
    m.duration = v->duration > 0 ? v->duration * av_q2d(v->time_base) : in.f->duration / (double)AV_TIME_BASE;
    AVRational r = av_guess_frame_rate(in.f, v, nullptr);
    m.fps = r.den ? av_q2d(r) : 0;
    // A clip with a frozen stretch has a lower average. The finest step between pictures tells the real rate.
    int n = avformat_index_get_entries_count(v);
    int64_t step = INT64_MAX, last = AV_NOPTS_VALUE;
    for (int i = 0; i < n; i++) {
        const AVIndexEntry* e = avformat_index_get_entry(v, i);
        if (last != AV_NOPTS_VALUE && e->timestamp > last) step = std::min(step, e->timestamp - last);
        last = e->timestamp;
        if (e->flags & AVINDEX_KEYFRAME) m.keys.push_back(std::max(0.0, e->timestamp * av_q2d(v->time_base) - startOf(v)));
    }
    if (step != INT64_MAX) {
        double fine = 1 / (step * av_q2d(v->time_base));
        if (fine > m.fps && fine < 500) m.fps = fine;
    }
    if (AVDictionaryEntry* c = av_dict_get(in.f->metadata, "comment", nullptr, 0)) m.blurred = !strncmp(c->value, "killcam blur", 12);
    for (unsigned i = 0; i < in.f->nb_streams; i++) {
        AVStream* s = in.f->streams[i];
        if (s->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        AVDictionaryEntry* t = av_dict_get(s->metadata, "handler_name", nullptr, 0);
        m.audio.push_back({(int)i, t ? t->value : ""});
    }
    // The mixed track exists for other programs. Here it would only double the separate ones.
    if (m.audio.size() > 1 && m.audio[0].name == "Todo junto") {
        m.mixStream = m.audio[0].stream;
        m.audio.erase(m.audio.begin());
    }
    else if (m.audio.size() == 1) m.audio[0].name = "Audio";
    return m;
}

// ---------------------------------------------------------------- pictures

bool VideoReader::open(const std::wstring& path, int threads) {
    close();
    if (avformat_open_input(&fc_, narrow(path).c_str(), nullptr, nullptr) < 0) {
        fc_ = nullptr;
        return false;
    }
    stream_ = av_find_best_stream(fc_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (stream_ < 0 || !(c_ = decoder(fc_->streams[stream_], threads))) {
        close();
        return false;
    }
    for (unsigned i = 0; i < fc_->nb_streams; i++)
        if ((int)i != stream_) fc_->streams[i]->discard = AVDISCARD_ALL;
    p_ = av_packet_alloc();
    draining_ = false;
    return true;
}

void VideoReader::close() {
    av_packet_free(&p_);
    avcodec_free_context(&c_);
    avformat_close_input(&fc_);
}

bool VideoReader::seek(double t) {
    if (!fc_) return false;
    AVStream* s = fc_->streams[stream_];
    int64_t ts = (int64_t)std::llround((std::max(0.0, t) + startOf(s)) / av_q2d(s->time_base));
    avcodec_flush_buffers(c_);
    draining_ = false;
    return av_seek_frame(fc_, stream_, ts, AVSEEK_FLAG_BACKWARD) >= 0 || av_seek_frame(fc_, stream_, ts, 0) >= 0;
}

FramePtr VideoReader::next(double* time) {
    FramePtr f(av_frame_alloc());
    for (;;) {
        int r = avcodec_receive_frame(c_, f.get());
        if (r >= 0) {
            AVStream* s = fc_->streams[stream_];
            *time = f->best_effort_timestamp * av_q2d(s->time_base) - startOf(s);
            return f;
        }
        if (r != AVERROR(EAGAIN) || draining_) return nullptr;
        r = av_read_frame(fc_, p_);
        if (r < 0) {
            draining_ = true;
            avcodec_send_packet(c_, nullptr);
            continue;
        }
        if (p_->stream_index == stream_) avcodec_send_packet(c_, p_);
        av_packet_unref(p_);
    }
}

Picture shrink(const AVFrame* f, int w, int h) {
    Picture o;
    if (!f || (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)) return o;
    o.width = w;
    o.height = h;
    o.bgra.resize((size_t)w * h);
    double scale = std::min((double)f->width / w, (double)f->height / h), ox = (f->width - w * scale) / 2, oy = (f->height - h * scale) / 2;
    bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
    bool hd = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720);
    float ky = full ? 1 : 255.f / 219, kc = full ? 1 : 255.f / 224, y0 = full ? 0 : 16;
    float rv = (hd ? 1.5748f : 1.402f) * kc, gu = (hd ? -.1873f : -.3441f) * kc, gv = (hd ? -.4681f : -.7141f) * kc, bu = (hd ? 1.8556f : 1.772f) * kc;
    auto mean = [&](int plane, int x0, int x1, int yy0, int yy1) {
        int sum = 0;
        for (int y = yy0; y < yy1; y++)
            for (int x = x0; x < x1; x++) sum += f->data[plane][y * f->linesize[plane] + x];
        return (float)sum / ((x1 - x0) * (yy1 - yy0));
    };
    auto byte = [](float v) { return (uint32_t)std::clamp(v + .5f, 0.f, 255.f); };
    for (int y = 0; y < h; y++) {
        int a = std::clamp((int)(oy + y * scale), 0, f->height - 1), b = std::clamp((int)(oy + (y + 1) * scale), a + 1, f->height);
        for (int x = 0; x < w; x++) {
            int l = std::clamp((int)(ox + x * scale), 0, f->width - 1), r = std::clamp((int)(ox + (x + 1) * scale), l + 1, f->width);
            float Y = (mean(0, l, r, a, b) - y0) * ky;
            int cl = l / 2, cr = std::max(cl + 1, r / 2), ca = a / 2, cb = std::max(ca + 1, b / 2);
            float U = mean(1, cl, cr, ca, cb) - 128, V = mean(2, cl, cr, ca, cb) - 128;
            o.bgra[(size_t)y * w + x] = 0xFF000000u | byte(Y + rv * V) << 16 | byte(Y + gu * U + gv * V) << 8 | byte(Y + bu * U);
        }
    }
    return o;
}

Picture grabPicture(const std::wstring& path, double t, int w, int h) {
    VideoReader r;
    double at;
    if (!r.open(path, 1)) return {};
    r.seek(t);
    return shrink(r.next(&at).get(), w, h);
}

// ---------------------------------------------------------------- sound

std::vector<int16_t> decodeTrack(const std::wstring& path, int stream, const std::atomic<bool>& stop) {
    std::vector<int16_t> out;
    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, narrow(path).c_str(), nullptr, nullptr) < 0) return out;
    if (stream < (int)fc->nb_streams) {
        for (unsigned i = 0; i < fc->nb_streams; i++)
            if ((int)i != stream) fc->streams[i]->discard = AVDISCARD_ALL;
        AVStream* s = fc->streams[stream];
        AVCodecContext* c = decoder(s, 1);
        AVPacket* p = av_packet_alloc();
        AVFrame* f = av_frame_alloc();
        const int64_t limit = (int64_t)kRate * 60 * 15;  // a whole match dropped in the folder should not fill the RAM
        auto take = [&] {
            while (avcodec_receive_frame(c, f) >= 0) {
                if (f->format != AV_SAMPLE_FMT_FLTP || !f->sample_rate) continue;
                double step = (double)f->sample_rate / kRate;
                int n = (int)(f->nb_samples / step);
                int64_t at = std::llround(f->best_effort_timestamp * av_q2d(s->time_base) * kRate);
                if (at < 0 || at + n > limit) continue;
                if (out.size() < (size_t)(at + n) * 2) out.resize((size_t)(at + n) * 2, 0);
                auto* l = (const float*)f->data[0];
                auto* r = f->ch_layout.nb_channels > 1 ? (const float*)f->data[1] : l;
                for (int i = 0; i < n; i++) {
                    int k = std::min((int)(i * step), f->nb_samples - 1);
                    out[(at + i) * 2] = (int16_t)std::clamp(l[k] * 32767.f, -32768.f, 32767.f);
                    out[(at + i) * 2 + 1] = (int16_t)std::clamp(r[k] * 32767.f, -32768.f, 32767.f);
                }
            }
        };
        while (c && !stop && av_read_frame(fc, p) >= 0) {
            if (p->stream_index == stream && avcodec_send_packet(c, p) >= 0) take();
            av_packet_unref(p);
        }
        if (c && !stop) {
            avcodec_send_packet(c, nullptr);
            take();
        }
        av_frame_free(&f);
        av_packet_free(&p);
        avcodec_free_context(&c);
    }
    avformat_close_input(&fc);
    return out;
}

// ---------------------------------------------------------------- cutting

std::string cutClip(const std::wstring& in, const std::wstring& out, double from, double to) {
    Input src(in);
    if (!src) return "no se pudo abrir el clip";
    AVFormatContext* oc = nullptr;
    std::string file = narrow(out), error;
    auto bad = [&](int r, const char* what) {
        if (r < 0 && error.empty()) error = std::string(what) + ": " + avText(r);
        return r < 0;
    };
    AVPacket* p = av_packet_alloc();
    do {
        if (bad(avformat_alloc_output_context2(&oc, nullptr, "mp4", file.c_str()), "mp4")) break;
        if (AVDictionaryEntry* c = av_dict_get(src.f->metadata, "comment", nullptr, 0)) av_dict_set(&oc->metadata, "comment", c->value, 0);  // a cut of a blur is still a blur
        std::vector<int> map(src.f->nb_streams, -1);
        for (unsigned i = 0; i < src.f->nb_streams; i++) {
            AVStream* s = src.f->streams[i];
            if (s->codecpar->codec_type != AVMEDIA_TYPE_VIDEO && s->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
            AVStream* o = avformat_new_stream(oc, nullptr);
            avcodec_parameters_copy(o->codecpar, s->codecpar);
            o->codecpar->codec_tag = o->codecpar->codec_id == AV_CODEC_ID_HEVC ? MKTAG('h', 'v', 'c', '1') : 0;
            o->time_base = s->time_base;
            o->avg_frame_rate = s->avg_frame_rate;
            o->disposition = s->disposition;
            av_dict_copy(&o->metadata, s->metadata, 0);
            map[i] = o->index;
        }
        AVStream* v = src.f->streams[src.video];
        int64_t ts = std::llround((from + startOf(v)) / av_q2d(v->time_base));
        av_seek_frame(src.f, src.video, ts + 1, AVSEEK_FLAG_BACKWARD);
        if (bad(avio_open(&oc->pb, file.c_str(), AVIO_FLAG_WRITE), "no se pudo crear el archivo")) break;
        AVDictionary* opt = nullptr;
        av_dict_set(&opt, "movflags", "+faststart", 0);
        int r = avformat_write_header(oc, &opt);
        av_dict_free(&opt);
        if (bad(r, "mp4")) break;
        double zero = -1;  // the time of the key frame the new clip begins with
        std::vector<AVPacket*> early;
        std::vector<bool> over(src.f->nb_streams, false);
        auto put = [&](AVPacket* q) {
            AVStream *s = src.f->streams[q->stream_index], *o = oc->streams[map[q->stream_index]];
            double t = q->pts * av_q2d(s->time_base);
            if (s != v && t + q->duration * av_q2d(s->time_base) <= zero) return;
            int64_t shift = std::llround(zero / av_q2d(s->time_base));
            q->pts -= shift;
            q->dts -= shift;
            av_packet_rescale_ts(q, s->time_base, o->time_base);
            q->stream_index = o->index;
            q->pos = -1;
            bad(av_interleaved_write_frame(oc, q), "escritura");
        };
        while (error.empty() && av_read_frame(src.f, p) >= 0) {
            int i = p->stream_index;
            AVStream* s = src.f->streams[i];
            double t = p->pts * av_q2d(s->time_base);
            if (map[i] < 0 || over[i]) {
                av_packet_unref(p);
                continue;
            }
            if (t - (s == v ? startOf(v) : 0) >= to - 1e-4) {
                over[i] = true;
                av_packet_unref(p);
                bool all = true;
                for (size_t k = 0; k < map.size(); k++) all = all && (map[k] < 0 || over[k]);
                if (all) break;
                continue;
            }
            if (zero < 0) {
                if (s != v) {
                    early.push_back(av_packet_clone(p));
                    av_packet_unref(p);
                    continue;
                }
                zero = t;
                for (AVPacket* e : early) put(e);
            }
            put(p);
            av_packet_unref(p);
        }
        for (AVPacket*& e : early) av_packet_free(&e);
        if (zero < 0 && error.empty()) error = "el recorte quedó vacío";
        if (error.empty()) bad(av_write_trailer(oc), "cierre del archivo");
    } while (false);
    av_packet_free(&p);
    if (oc) {
        if (oc->pb && avio_closep(&oc->pb) < 0 && error.empty()) error = "no se pudo terminar de escribir (¿disco lleno?)";
        avformat_free_context(oc);
    }
    return error;
}

// ---------------------------------------------------------------- player

bool Player::open(const std::wstring& path, const MediaInfo& info, bool withSound) {
    close();
    path_ = path;
    info_ = info;
    stop_ = playing_ = soundReady_ = soundWorks_ = false;
    for (auto& b : mix_) b = true;
    shots_.clear();
    seekTo_ = 0;
    serial_ = 0;
    shown_ = -1;
    seekPending_ = ended_ = false;
    anchor(0);
    size_t n = withSound ? info.audio.size() : 0;
    pcm_.assign(n, {});
    peaks_.assign(n, {});
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    open_ = true;
    video_ = std::thread([this] { videoLoop(); });
    if (n) sound_ = std::thread([this] { soundLoop(); });
    return true;
}

void Player::close() {
    if (!open_) return;
    {
        std::lock_guard<std::mutex> l(m_);
        stop_ = true;
    }
    cv_.notify_all();
    SetEvent(wake_);
    video_.join();
    if (sound_.joinable()) sound_.join();
    CloseHandle(wake_);
    shots_.clear();
    pcm_.clear();
    peaks_.clear();
    open_ = false;
    playing_ = false;
}

void Player::anchor(double t) {
    base_ = t;
    baseTime_ = now100();
}

double Player::position() {
    std::lock_guard<std::mutex> l(m_);
    double t = playing_ ? base_ + (now100() - baseTime_) / 1e7 : base_;
    return std::min(t, info_.duration);
}

void Player::play(bool on) {
    double t = position();
    std::lock_guard<std::mutex> l(m_);
    anchor(t);
    playing_ = on;
    SetEvent(wake_);
}

void Player::seek(double t) {
    t = std::clamp(t, 0.0, std::max(0.0, info_.duration - .001));
    {
        std::lock_guard<std::mutex> l(m_);
        anchor(t);
        seekTo_ = t;
        seekPending_ = true;
        ended_ = false;
        serial_++;
    }
    cv_.notify_all();
    SetEvent(wake_);
}

void Player::videoLoop() {
    VideoReader r;
    int threads = std::clamp((int)std::thread::hardware_concurrency() / 2, 1, 6);
    if (!r.open(path_, threads)) return;
    double skipUntil = -1;
    int serial = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> l(m_);
            cv_.wait(l, [&] { return stop_ || seekPending_ || (!ended_ && shots_.size() < 5); });
            if (stop_) return;
            if (seekPending_) {
                seekPending_ = false;
                skipUntil = seekTo_;
                serial = serial_;
                shots_.clear();
                l.unlock();
                r.seek(skipUntil);
            }
        }
        double t;
        FramePtr f = r.next(&t);
        std::lock_guard<std::mutex> l(m_);
        if (seekPending_) continue;
        if (!f) {
            ended_ = true;
            continue;
        }
        // After a seek, decode up to the exact picture that was asked for.
        if (t + .5 / std::max(1.0, info_.fps) < skipUntil) {
            if (!shots_.empty()) shots_.clear();
            shots_.push_back({std::move(f), t, serial});  // kept in case it is the last one before a frozen stretch
            continue;
        }
        if (skipUntil >= 0 && !shots_.empty() && t > skipUntil + 1.5 / std::max(1.0, info_.fps)) shots_.front().t = skipUntil;
        else if (skipUntil >= 0) shots_.clear();
        skipUntil = -1;
        shots_.push_back({std::move(f), t, serial});
    }
}

FramePtr Player::picture() {
    double now = position(), slack = .25 / std::max(1.0, info_.fps);
    FramePtr best;
    {
        std::lock_guard<std::mutex> l(m_);
        if (seekPending_) return nullptr;
        while (!shots_.empty() && shots_.front().serial != serial_) shots_.pop_front();
        while (!shots_.empty() && (shots_.front().t <= now + slack || (shown_ != serial_ && shots_.front().t <= now + .05))) {
            best = std::move(shots_.front().f);
            shown_ = serial_;
            shots_.pop_front();
        }
    }
    if (best) cv_.notify_all();
    return best;
}

float Player::level(int track, double from, double to) {
    if (!soundReady_ || track >= (int)peaks_.size()) return -1;
    auto& p = peaks_[track];
    size_t a = (size_t)(std::max(0.0, from) * 100), b = std::max(a + 1, (size_t)(to * 100));
    float m = 0;
    for (size_t i = a; i < b && i < p.size(); i++) m = std::max(m, p[i]);
    return m;
}

void Player::soundLoop() {
    for (size_t i = 0; i < pcm_.size() && !stop_; i++) {
        pcm_[i] = decodeTrack(path_, info_.audio[i].stream, stop_);
        auto& d = pcm_[i];
        peaks_[i].resize(d.size() / 960 + 1);
        for (size_t k = 0; k < d.size(); k++) peaks_[i][k / 960] = std::max(peaks_[i][k / 960], std::abs(d[k]) / 32768.f);
    }
    if (stop_) return;
    soundReady_ = true;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static const CLSID kEnum = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    while (!stop_) {
        ComPtr<IMMDeviceEnumerator> e;
        ComPtr<IMMDevice> d;
        ComPtr<IAudioClient> c;
        ComPtr<IAudioRenderClient> r;
        WAVEFORMATEX w{};
        w.wFormatTag = WAVE_FORMAT_PCM;
        w.nChannels = 2;
        w.nSamplesPerSec = kRate;
        w.wBitsPerSample = 16;
        w.nBlockAlign = 4;
        w.nAvgBytesPerSec = kRate * 4;
        UINT32 size = 0;
        HRESULT hr = CoCreateInstance(kEnum, nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)e.GetAddressOf());
        if (SUCCEEDED(hr)) hr = e->GetDefaultAudioEndpoint(eRender, eConsole, &d);
        if (SUCCEEDED(hr)) hr = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)c.GetAddressOf());
        if (SUCCEEDED(hr)) hr = c->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | 0x80000000 | 0x08000000, 40 * 10000, 0, &w, nullptr);
        if (SUCCEEDED(hr)) hr = c->SetEventHandle(ev);
        if (SUCCEEDED(hr)) hr = c->GetBufferSize(&size);
        if (SUCCEEDED(hr)) hr = c->GetService(__uuidof(IAudioRenderClient), (void**)r.GetAddressOf());
        if (SUCCEEDED(hr)) hr = c->Start();
        int64_t cursor = -1;
        while (SUCCEEDED(hr) && !stop_) {
            WaitForSingleObject(ev, 200);
            UINT32 queued = 0;
            if (FAILED(hr = c->GetCurrentPadding(&queued))) break;
            UINT32 n = size - queued;
            BYTE* b = nullptr;
            if (!n) continue;
            if (FAILED(hr = r->GetBuffer(n, &b))) break;
            auto* o = (int16_t*)b;
            if (!playing_) {
                cursor = -1;
                r->ReleaseBuffer(n, AUDCLNT_BUFFERFLAGS_SILENT);
                continue;
            }
            // What we write now is heard after what is already queued. Only correct a visible difference.
            int64_t want = (int64_t)((position() + (double)queued / kRate) * kRate);
            if (cursor < 0 || std::llabs(cursor - want) > kRate * 40 / 1000) cursor = std::max<int64_t>(0, want);
            for (UINT32 i = 0; i < n; i++, cursor++) {
                int l = 0, rr = 0;
                for (size_t t = 0; t < pcm_.size(); t++)
                    if (mix_[t] && (size_t)cursor * 2 + 1 < pcm_[t].size()) {
                        l += pcm_[t][cursor * 2];
                        rr += pcm_[t][cursor * 2 + 1];
                    }
                o[i * 2] = (int16_t)std::clamp(l, -32768, 32767);
                o[i * 2 + 1] = (int16_t)std::clamp(rr, -32768, 32767);
            }
            r->ReleaseBuffer(n, 0);
        }
        if (c) c->Stop();
        if (!stop_) WaitForSingleObject(wake_, 1500);  // headphones unplugged, or no sound card: try again
    }
    CloseHandle(ev);
    CoUninitialize();
}
