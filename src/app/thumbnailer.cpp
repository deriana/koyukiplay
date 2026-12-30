#include "app/thumbnailer.hpp"

#include "demux/ffmpeg_raii.hpp"

#include <algorithm>
#include <utility>

namespace koyuki::app {

namespace {

// Moving the mouse by less than a slot shows the same picture.
constexpr int64_t kSlots = 200;
constexpr int64_t kShortestSlotNs = 1'000'000'000LL;
constexpr size_t kCachedPictures = 64;

[[nodiscard]] Thumbnail scale_down(const AVFrame& frame, AVRational sample_aspect) {
    double width = frame.width;
    const double height = frame.height;
    if (sample_aspect.num > 0 && sample_aspect.den > 0) {
        width *= av_q2d(sample_aspect);
    }
    const double scale = std::min(Thumbnail::kMaxWidth / width, Thumbnail::kMaxHeight / height);
    Thumbnail out{};
    out.width = std::clamp(static_cast<int>(width * scale + 0.5), 1, Thumbnail::kMaxWidth);
    out.height = std::clamp(static_cast<int>(height * scale + 0.5), 1, Thumbnail::kMaxHeight);

    const auto format = static_cast<AVPixelFormat>(frame.format);
    const demux::SwsContextPtr sws(sws_getContext(frame.width,
                                                  frame.height,
                                                  format,
                                                  out.width,
                                                  out.height,
                                                  AV_PIX_FMT_RGBA,
                                                  SWS_AREA,
                                                  nullptr,
                                                  nullptr,
                                                  nullptr));
    if (!sws) {
        return {};
    }
    const bool standard_definition =
        frame.colorspace == AVCOL_SPC_SMPTE170M || frame.colorspace == AVCOL_SPC_BT470BG ||
        (frame.colorspace == AVCOL_SPC_UNSPECIFIED && frame.height < 720);
    const int* coefficients =
        sws_getCoefficients(frame.colorspace == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020
                            : standard_definition                   ? SWS_CS_ITU601
                                                                    : SWS_CS_ITU709);
    (void)sws_setColorspaceDetails(sws.get(),
                                   coefficients,
                                   frame.color_range == AVCOL_RANGE_JPEG ? 1 : 0,
                                   sws_getCoefficients(SWS_CS_DEFAULT),
                                   1,
                                   0,
                                   1 << 16,
                                   1 << 16);

    // Some of the scaler's fast paths write past the end of a line.
    constexpr int kPadding = 16;
    const int stride = out.width * 4 + kPadding * 4;
    std::vector<uint8_t> padded(static_cast<size_t>(stride) * static_cast<size_t>(out.height) + 64);
    uint8_t* planes[] = {padded.data()};
    const int strides[] = {stride};
    if (sws_scale(sws.get(), frame.data, frame.linesize, 0, frame.height, planes, strides) <= 0) {
        return {};
    }
    const size_t row = static_cast<size_t>(out.width) * 4U;
    out.rgba.reserve(row * static_cast<size_t>(out.height));
    for (int y = 0; y < out.height; ++y) {
        const auto line = padded.begin() + static_cast<ptrdiff_t>(y) * stride;
        out.rgba.insert(out.rgba.end(), line, line + static_cast<ptrdiff_t>(row));
    }
    return out;
}

} // namespace

struct Thumbnailer::Source {
    demux::AVFormatContextPtr format{};
    demux::AVCodecContextPtr decoder{};
    AVStream* stream{nullptr};

    bool open(const std::string& path, const AVIOInterruptCB& interrupt) {
        AVFormatContext* raw = avformat_alloc_context();
        if (raw == nullptr) {
            return false;
        }
        raw->interrupt_callback = interrupt;
        if (avformat_open_input(&raw, path.c_str(), nullptr, nullptr) < 0) {
            return false;
        }
        format.reset(raw);
        if (avformat_find_stream_info(raw, nullptr) < 0) {
            return false;
        }
        const AVCodec* codec = nullptr;
        const int index = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (index < 0 || codec == nullptr) {
            return false;
        }
        stream = raw->streams[index];
        if ((stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0) {
            return false;
        }
        for (unsigned i = 0; i < raw->nb_streams; ++i) {
            raw->streams[i]->discard = static_cast<int>(i) == index ? AVDISCARD_NONKEY : AVDISCARD_ALL;
        }
        decoder.reset(avcodec_alloc_context3(codec));
        if (!decoder || avcodec_parameters_to_context(decoder.get(), stream->codecpar) < 0) {
            return false;
        }
        decoder->thread_count = 2;
        decoder->thread_type = FF_THREAD_SLICE;
        decoder->skip_frame = AVDISCARD_NONKEY;
        decoder->skip_loop_filter = AVDISCARD_ALL;
        return avcodec_open2(decoder.get(), codec, nullptr) >= 0;
    }

    [[nodiscard]] Thumbnail picture_at(int64_t time_ns) {
        const int64_t first = format->start_time != AV_NOPTS_VALUE ? format->start_time : 0;
        const demux::AVPacketPtr packet = demux::make_av_packet();
        const demux::AVFramePtr frame = demux::make_av_frame();
        if (!packet || !frame ||
            av_seek_frame(format.get(), -1, first + time_ns / 1000, AVSEEK_FLAG_BACKWARD) < 0) {
            return {};
        }
        avcodec_flush_buffers(decoder.get());
        constexpr int kMostPackets = 200;
        for (int i = 0; i < kMostPackets; ++i) {
            const int read = av_read_frame(format.get(), packet.get());
            if (read == AVERROR_EXIT) {
                return {};
            }
            if (read >= 0 && packet->stream_index != stream->index) {
                av_packet_unref(packet.get());
                continue;
            }
            // One picture is enough, so the decoder is asked for it without waiting for more.
            (void)avcodec_send_packet(decoder.get(), read >= 0 ? packet.get() : nullptr);
            const bool sent = read >= 0;
            av_packet_unref(packet.get());
            if (sent) {
                (void)avcodec_send_packet(decoder.get(), nullptr);
            }
            if (avcodec_receive_frame(decoder.get(), frame.get()) >= 0) {
                const AVRational aspect =
                    av_guess_sample_aspect_ratio(format.get(), stream, frame.get());
                return scale_down(*frame, aspect);
            }
            if (!sent) {
                return {};
            }
            avcodec_flush_buffers(decoder.get());
        }
        return {};
    }
};

Thumbnailer::Thumbnailer() : worker_([this]() { run(); }) {}

Thumbnailer::~Thumbnailer() noexcept {
    stop_.store(true, std::memory_order_release);
    { const std::scoped_lock lock(mutex_); }
    wake_.notify_one();
    worker_.join();
}

void Thumbnailer::set_file(const std::string& utf8_path) {
    {
        const std::scoped_lock lock(mutex_);
        path_ = utf8_path;
        current_file_.store(++file_number_, std::memory_order_release);
        wanted_slot_.reset();
        ready_.reset();
    }
    wake_.notify_one(); // The worker lets go of the old file.
}

void Thumbnailer::request(int64_t time_ns, int64_t duration_ns) {
    const int64_t slot_length = std::max(duration_ns / kSlots, kShortestSlotNs);
    {
        const std::scoped_lock lock(mutex_);
        if (path_.empty()) {
            return;
        }
        slot_length_ns_ = slot_length;
        wanted_slot_ = std::max<int64_t>(time_ns, 0) / slot_length;
    }
    wake_.notify_one();
}

std::optional<Thumbnail> Thumbnailer::take() {
    const std::scoped_lock lock(mutex_);
    return std::exchange(ready_, std::nullopt);
}

bool Thumbnailer::outdated() const noexcept {
    return stop_.load(std::memory_order_acquire) ||
           current_file_.load(std::memory_order_acquire) != working_on_;
}

void Thumbnailer::run() {
    const AVIOInterruptCB interrupt{
        [](void* self) { return static_cast<const Thumbnailer*>(self)->outdated() ? 1 : 0; }, this};
    std::optional<Source> source;
    bool usable = false;

    std::unique_lock lock(mutex_);
    while (!stop_.load(std::memory_order_acquire)) {
        if (working_on_ != file_number_) {
            working_on_ = file_number_;
            cache_.clear();
            usable = true;
            source.reset(); // Also closes the file, so that it can be moved or deleted.
        }
        if (!wanted_slot_ || !usable) {
            wake_.wait(lock);
            continue;
        }
        const int64_t slot = *std::exchange(wanted_slot_, std::nullopt);
        const int64_t time_ns = slot * slot_length_ns_ + slot_length_ns_ / 2;
        const std::string path = path_;
        lock.unlock();

        const auto known = std::find_if(cache_.begin(), cache_.end(), [slot](const Cached& entry) {
            return entry.slot == slot;
        });
        Thumbnail picture{};
        if (known != cache_.end()) {
            picture = known->picture;
        } else {
            if (!source) {
                usable = source.emplace().open(path, interrupt);
            }
            if (usable) {
                picture = source->picture_at(time_ns);
            }
            if (!picture.rgba.empty() && !outdated()) {
                if (cache_.size() >= kCachedPictures) {
                    cache_.pop_front();
                }
                cache_.push_back({slot, picture});
            }
        }

        lock.lock();
        if (!picture.rgba.empty() && working_on_ == file_number_) {
            ready_ = std::move(picture);
        }
    }
}

} // namespace koyuki::app
