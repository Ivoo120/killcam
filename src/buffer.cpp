#include "buffer.h"

#include <algorithm>
#include <cmath>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

void VideoBuffer::reset(std::shared_ptr<VideoFormat> f) {
    std::lock_guard<std::mutex> l(m_);
    q_.clear();
    bytes_ = 0;
    f_ = std::move(f);
}

void VideoBuffer::push(VideoPacket p, int64_t keep) {
    std::lock_guard<std::mutex> l(m_);
    bytes_ += p.data->size;
    int64_t oldest = p.time - keep;
    q_.push_back(std::move(p));
    // Drop whole groups: the buffer must always begin with a key frame that is older than what we promise to keep.
    for (;;) {
        size_t next = 1;
        while (next < q_.size() && !q_[next].key) next++;
        if (next >= q_.size() || q_[next].time > oldest) break;
        while (next--) {
            bytes_ -= q_.front().data->size;
            q_.pop_front();
        }
    }
}

std::vector<VideoPacket> VideoBuffer::copy(int64_t from, int64_t to, std::shared_ptr<VideoFormat>& f) {
    std::lock_guard<std::mutex> l(m_);
    f = f_;
    size_t start = q_.size();
    for (size_t i = 0; i < q_.size() && q_[i].time <= to; i++)
        if (q_[i].key && (start == q_.size() || q_[i].time <= from)) start = i;
    std::vector<VideoPacket> out;
    for (size_t i = start; i < q_.size() && q_[i].time <= to; i++) out.push_back(q_[i]);
    return out;
}

int64_t VideoBuffer::length() {
    std::lock_guard<std::mutex> l(m_);
    return q_.empty() ? 0 : q_.back().time - q_.front().time;
}

int64_t VideoBuffer::last() {
    std::lock_guard<std::mutex> l(m_);
    return q_.empty() ? 0 : q_.back().time;
}

size_t VideoBuffer::bytes() {
    std::lock_guard<std::mutex> l(m_);
    return bytes_;
}

void AudioBuffer::resize(int seconds) {
    std::lock_guard<std::mutex> l(m_);
    cap_ = (int64_t)seconds * kRate;
    d_.assign(cap_ * 2, 0);
    begin_ = end_ = 0;
}

void AudioBuffer::put(int64_t at, const int16_t* pcm, int64_t frames) {
    while (frames > 0) {
        int64_t i = at % cap_, n = std::min(frames, cap_ - i);
        if (pcm) {
            std::copy(pcm, pcm + n * 2, d_.begin() + i * 2);
            pcm += n * 2;
        } else {
            std::fill_n(d_.begin() + i * 2, n * 2, 0);
        }
        at += n;
        frames -= n;
    }
}

void AudioBuffer::write(int64_t time, const int16_t* pcm, int frames) {
    std::lock_guard<std::mutex> l(m_);
    if (!cap_ || frames <= 0 || frames > cap_) return;
    int64_t at = toIndex(time);
    // Packets arrive back to back with a little timing noise: glue them. Only a real gap (30 ms) moves the cursor.
    if (end_ && std::llabs(at - end_) < kRate * 30 / 1000) at = end_;
    if (!end_ || at > end_ + cap_) begin_ = end_ = at;
    if (at < end_) {
        int64_t skip = end_ - at;
        if (skip >= frames) return;
        if (pcm) pcm += skip * 2;
        frames -= (int)skip;
        at = end_;
    }
    put(end_, nullptr, at - end_);
    put(at, pcm, frames);
    end_ = at + frames;
}

std::vector<int16_t> AudioBuffer::copy(int64_t from, int frames) {
    std::lock_guard<std::mutex> l(m_);
    std::vector<int16_t> out((size_t)frames * 2, 0);
    int64_t at = toIndex(from), lo = std::max({at, begin_, end_ - cap_}), hi = std::min(at + frames, end_);
    for (int64_t i = lo; i < hi; i++) {
        out[(i - at) * 2] = d_[i % cap_ * 2];
        out[(i - at) * 2 + 1] = d_[i % cap_ * 2 + 1];
    }
    return out;
}

namespace {

struct Fail {
    std::string what;
};

void check(int r, const char* what) {
    if (r >= 0) return;
    char e[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(r, e, sizeof e);
    throw Fail{std::string(what) + ": " + e};
}

struct AudioTrack {
    std::string name;
    std::vector<int16_t> pcm;
    AVStream* st = nullptr;
    std::vector<std::shared_ptr<AVPacket>> packets;
};

std::shared_ptr<AVPacket> newPacket() {
    return {av_packet_alloc(), [](AVPacket* p) { av_packet_free(&p); }};
}

void encodeAudio(AudioTrack& t, int bitrate) {
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    std::shared_ptr<AVCodecContext> c(avcodec_alloc_context3(codec), [](AVCodecContext* p) { avcodec_free_context(&p); });
    c->sample_rate = AudioBuffer::kRate;
    c->sample_fmt = AV_SAMPLE_FMT_FLTP;
    c->bit_rate = bitrate;
    c->time_base = {1, AudioBuffer::kRate};
    av_channel_layout_default(&c->ch_layout, 2);
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    check(avcodec_open2(c.get(), codec, nullptr), "audio encoder");
    t.st->time_base = c->time_base;
    check(avcodec_parameters_from_context(t.st->codecpar, c.get()), "audio parameters");

    std::shared_ptr<AVFrame> f(av_frame_alloc(), [](AVFrame* p) { av_frame_free(&p); });
    f->format = c->sample_fmt;
    f->nb_samples = c->frame_size;
    f->sample_rate = c->sample_rate;
    av_channel_layout_copy(&f->ch_layout, &c->ch_layout);
    check(av_frame_get_buffer(f.get(), 0), "audio frame");

    auto drain = [&] {
        for (;;) {
            auto p = newPacket();
            int r = avcodec_receive_packet(c.get(), p.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return;
            check(r, "audio packet");
            p->stream_index = t.st->index;
            t.packets.push_back(p);
        }
    };
    int64_t total = (int64_t)t.pcm.size() / 2;
    for (int64_t at = 0; at < total; at += c->frame_size) {
        check(av_frame_make_writable(f.get()), "audio frame");
        auto* l = (float*)f->data[0];
        auto* r = (float*)f->data[1];
        for (int i = 0; i < c->frame_size; i++) {
            bool in = at + i < total;
            l[i] = in ? t.pcm[(at + i) * 2] / 32768.f : 0;
            r[i] = in ? t.pcm[(at + i) * 2 + 1] / 32768.f : 0;
        }
        f->pts = at;
        check(avcodec_send_frame(c.get(), f.get()), "audio frame");
        drain();
    }
    check(avcodec_send_frame(c.get(), nullptr), "audio flush");
    drain();
}

}  // namespace

Clip copyClip(VideoBuffer& video, const std::vector<TrackPtr>& tracks, int64_t from, int64_t to) {
    Clip c;
    c.video = video.copy(from, to, c.format);
    if (c.video.empty() || !c.format) return c;
    int64_t t0 = c.video.front().time;
    int frames = (int)AudioBuffer::toIndex(c.video.back().time + kSecond / c.format->fps - t0);
    // With the whole PC in one track, adding each program again would double it.
    const Track* whole = nullptr;
    for (auto& t : tracks) if (t->everything && (!whole || t->kind == Source::PcSound)) whole = t.get();
    for (auto& t : tracks) {
        Clip::Sound s{narrow(t->name), t->buf.copy(t0, frames), !whole || t.get() == whole || t->kind == Source::Mic};
        // A muted source leaves no empty track behind, unless it was heard earlier in the clip.
        if (t->gain == 0 && std::all_of(s.pcm.begin(), s.pcm.end(), [](int16_t v) { return v == 0; })) continue;
        c.sounds.push_back(std::move(s));
    }
    return c;
}

std::string writeClip(const std::wstring& path, const Clip& clip) {
    AVFormatContext* oc = nullptr;
    std::string file = narrow(path), error;
    try {
        if (clip.video.empty() || !clip.format) throw Fail{"todavía no hay nada grabado"};
        const auto& video = clip.video;
        const VideoFormat& f = *clip.format;
        int64_t t0 = video.front().time;

        std::vector<AudioTrack> tracks;
        std::vector<int> mix;
        for (auto& s : clip.sounds) {
            mix.resize(s.pcm.size());
            if (s.inMix) for (size_t i = 0; i < s.pcm.size(); i++) mix[i] += s.pcm[i];
            tracks.push_back(AudioTrack{s.name, s.pcm});
        }
        if (!tracks.empty() && !clip.mix.empty()) tracks.insert(tracks.begin(), AudioTrack{"Todo junto", clip.mix});
        else if (!tracks.empty()) {  // Discord, WhatsApp and most players only play the first track: that one has it all
            std::vector<int16_t> all(mix.size());
            for (size_t i = 0; i < mix.size(); i++) all[i] = (int16_t)std::clamp(mix[i], -32768, 32767);
            tracks.insert(tracks.begin(), AudioTrack{"Todo junto", std::move(all)});
        }

        check(avformat_alloc_output_context2(&oc, nullptr, "mp4", file.c_str()), "mp4");
        AVStream* vs = avformat_new_stream(oc, nullptr);
        check(avcodec_parameters_copy(vs->codecpar, f.par), "video parameters");
        // H.265 tagged "hvc1": the way Apple, Premiere and most players expect it in an MP4.
        vs->codecpar->codec_tag = vs->codecpar->codec_id == AV_CODEC_ID_HEVC ? MKTAG('h', 'v', 'c', '1') : 0;
        vs->time_base = {1, f.fps * 256};
        vs->avg_frame_rate = vs->r_frame_rate = {f.fps, 1};
        for (size_t i = 0; i < tracks.size(); i++) {
            AudioTrack& t = tracks[i];
            t.st = avformat_new_stream(oc, nullptr);
            t.st->disposition = i ? 0 : AV_DISPOSITION_DEFAULT;
            av_dict_set(&t.st->metadata, "handler_name", t.name.c_str(), 0);
            av_dict_set(&t.st->metadata, "title", t.name.c_str(), 0);
            encodeAudio(t, std::clamp(clip.audioKbps, 96, 320) * 1000);
        }
        if (!clip.note.empty()) av_dict_set(&oc->metadata, "comment", clip.note.c_str(), 0);
        check(avio_open(&oc->pb, file.c_str(), AVIO_FLAG_WRITE), "no se pudo crear el archivo");
        AVDictionary* opt = nullptr;
        av_dict_set(&opt, "movflags", "+faststart", 0);
        int r = avformat_write_header(oc, &opt);
        av_dict_free(&opt);
        check(r, "mp4 header");

        // Merge by time so any player can stream the file.
        std::vector<size_t> next(tracks.size(), 0);
        AVRational hns{1, (int)kSecond}, arate{1, AudioBuffer::kRate};
        auto flushAudio = [&](int64_t until) {
            for (size_t i = 0; i < tracks.size(); i++)
                while (next[i] < tracks[i].packets.size()) {
                    AVPacket* p = tracks[i].packets[next[i]].get();
                    if (av_rescale_q(p->pts, arate, hns) > until) break;
                    av_packet_rescale_ts(p, arate, tracks[i].st->time_base);
                    check(av_interleaved_write_frame(oc, p), "escritura");
                    next[i]++;
                }
        };
        std::shared_ptr<AVPacket> p = newPacket();
        for (size_t i = 0; i < video.size(); i++) {
            int64_t t = video[i].time - t0;
            flushAudio(t);
            check(av_packet_ref(p.get(), video[i].data.get()), "video packet");
            p->stream_index = vs->index;
            // Snap to the frame grid, so editors see a constant frame rate.
            AVRational grid{1, f.fps};
            p->pts = p->dts = av_rescale_q(av_rescale_q_rnd(t, hns, grid, AV_ROUND_NEAR_INF), grid, vs->time_base);
            p->duration = av_rescale_q(1, grid, vs->time_base);
            p->flags = video[i].key ? AV_PKT_FLAG_KEY : 0;
            check(av_interleaved_write_frame(oc, p.get()), "escritura");
        }
        flushAudio(INT64_MAX);
        check(av_write_trailer(oc), "cierre del archivo");
    } catch (const Fail& e) {
        error = e.what;
    }
    if (oc) {
        if (oc->pb) {
            int r = avio_closep(&oc->pb);
            if (r < 0 && error.empty()) error = "no se pudo terminar de escribir (¿disco lleno?)";
        }
        avformat_free_context(oc);
    }
    return error;
}
