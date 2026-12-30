#include "demux/media_source.hpp"

#include "core/logger.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace koyuki::demux {

namespace {

[[nodiscard]] std::string dict_get(const AVDictionary* dict, const char* key) {
    if (dict == nullptr || key == nullptr) {
        return {};
    }
    const AVDictionaryEntry* entry = av_dict_get(dict, key, nullptr, 0);
    return (entry != nullptr && entry->value != nullptr) ? std::string(entry->value) : std::string{};
}

[[nodiscard]] bool ends_with_ci(std::string_view text, std::string_view suffix) noexcept {
    if (text.size() < suffix.size()) {
        return false;
    }
    const size_t offset = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        const auto a = static_cast<unsigned char>(text[offset + i]);
        const auto b = static_cast<unsigned char>(suffix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool is_font_attachment(const AVStream* stream, std::string_view filename) noexcept {
    if (stream == nullptr || stream->codecpar == nullptr ||
        stream->codecpar->codec_type != AVMEDIA_TYPE_ATTACHMENT) {
        return false;
    }
    if (stream->codecpar->codec_id == AV_CODEC_ID_TTF ||
        stream->codecpar->codec_id == AV_CODEC_ID_OTF) {
        return true;
    }
    if (ends_with_ci(filename, ".ttf") || ends_with_ci(filename, ".otf") ||
        ends_with_ci(filename, ".ttc") || ends_with_ci(filename, ".woff")) {
        return true;
    }
    const std::string mime = dict_get(stream->metadata, "mimetype");
    return mime.find("font") != std::string::npos || mime.find("truetype") != std::string::npos ||
           mime.find("opentype") != std::string::npos;
}

[[nodiscard]] bool is_ass_subtitle_codec(AVCodecID id) noexcept {
    return id == AV_CODEC_ID_ASS || id == AV_CODEC_ID_SSA;
}

[[nodiscard]] bool is_text_subtitle_codec(AVCodecID id) noexcept {
    return is_ass_subtitle_codec(id) || id == AV_CODEC_ID_SUBRIP || id == AV_CODEC_ID_SRT ||
           id == AV_CODEC_ID_TEXT || id == AV_CODEC_ID_WEBVTT || id == AV_CODEC_ID_MOV_TEXT;
}

} // namespace

core::Result<MediaInfo> MediaSource::open(std::string_view utf8_path) {
    close();

    if (utf8_path.empty()) {
        return core::Error{core::ErrorCode::InvalidArgument, "empty media file path"};
    }

    const std::string path_str(utf8_path);
    AVFormatContext* raw_ctx = nullptr;
    int ret = avformat_open_input(&raw_ctx, path_str.c_str(), nullptr, nullptr);
    if (ret < 0) {
        return ffmpeg_error(ret, "avformat_open_input failed");
    }
    AVFormatContextPtr ctx(raw_ctx);

    ret = avformat_find_stream_info(ctx.get(), nullptr);
    if (ret < 0) {
        return ffmpeg_error(ret, "avformat_find_stream_info failed");
    }

    MediaInfo info{};
    info.path = path_str;
    if (ctx->duration != AV_NOPTS_VALUE && ctx->duration > 0) {
        info.duration_ns = ctx->duration * (1'000'000'000LL / AV_TIME_BASE);
    }

    info.video_stream_index = av_find_best_stream(ctx.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    info.audio_stream_index =
        av_find_best_stream(ctx.get(), AVMEDIA_TYPE_AUDIO, -1, info.video_stream_index, nullptr, 0);

    // Enumerate all audio tracks, text/ASS subtitle tracks, and embedded MKV font attachments.
    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
        const AVStream* st = ctx->streams[i];
        if (st == nullptr || st->codecpar == nullptr) {
            continue;
        }
        const int idx = static_cast<int>(i);
        const bool is_def = (st->disposition & AV_DISPOSITION_DEFAULT) != 0;

        if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            AudioTrackInfo track{};
            track.stream_index = idx;
            track.language = dict_get(st->metadata, "language");
            track.title = dict_get(st->metadata, "title");
            if (const char* name = avcodec_get_name(st->codecpar->codec_id); name != nullptr) {
                track.codec = name;
            }
            track.sample_rate = st->codecpar->sample_rate;
            track.channels = st->codecpar->ch_layout.nb_channels;
            track.is_default = is_def;
            if (idx == info.audio_stream_index) {
                info.default_audio_track = static_cast<int32_t>(info.audio_tracks.size());
            }
            info.audio_tracks.push_back(std::move(track));
        } else if (st->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE) {
            SubtitleTrackInfo track{};
            track.stream_index = idx;
            track.language = dict_get(st->metadata, "language");
            track.title = dict_get(st->metadata, "title");
            if (const char* name = avcodec_get_name(st->codecpar->codec_id); name != nullptr) {
                track.codec = name;
            }
            track.is_ass = is_ass_subtitle_codec(st->codecpar->codec_id);
            track.is_text = is_text_subtitle_codec(st->codecpar->codec_id);
            track.is_default = is_def;

            if (track.is_text) {
                const int32_t track_pos = static_cast<int32_t>(info.subtitle_tracks.size());
                if (info.default_subtitle_track < 0 ||
                    (track.is_default &&
                     !info.subtitle_tracks[static_cast<size_t>(info.default_subtitle_track)]
                          .is_default)) {
                    info.default_subtitle_track = track_pos;
                    info.subtitle_stream_index = idx;
                }
                info.subtitle_tracks.push_back(std::move(track));
            }
        } else if (st->codecpar->codec_type == AVMEDIA_TYPE_ATTACHMENT) {
            const std::string fname = dict_get(st->metadata, "filename");
            if (is_font_attachment(st, fname) && st->codecpar->extradata != nullptr &&
                st->codecpar->extradata_size > 0) {
                EmbeddedFont font{};
                font.filename = fname.empty() ? ("font_" + std::to_string(i) + ".ttf") : fname;
                font.data.assign(st->codecpar->extradata,
                                 st->codecpar->extradata + st->codecpar->extradata_size);
                info.embedded_fonts.push_back(std::move(font));
            }
        }
    }

    if (info.video_stream_index < 0 && info.audio_stream_index < 0) {
        return core::Error{core::ErrorCode::Unsupported, "no playable video or audio stream found"};
    }

    if (info.default_audio_track < 0 && !info.audio_tracks.empty()) {
        info.default_audio_track = 0;
        info.audio_stream_index = info.audio_tracks[0].stream_index;
    }

    if (info.video_stream_index >= 0) {
        const AVStream* vs = ctx->streams[info.video_stream_index];
        info.width = vs->codecpar->width;
        info.height = vs->codecpar->height;
        const AVRational fr = av_guess_frame_rate(ctx.get(), const_cast<AVStream*>(vs), nullptr);
        if (fr.num > 0 && fr.den > 0) {
            info.fps = av_q2d(fr);
        }
        if (const char* name = avcodec_get_name(vs->codecpar->codec_id); name != nullptr) {
            info.video_codec = name;
        }
    }

    if (info.audio_stream_index >= 0) {
        const AVStream* as = ctx->streams[info.audio_stream_index];
        info.sample_rate = as->codecpar->sample_rate;
        info.channels = as->codecpar->ch_layout.nb_channels;
        if (const char* name = avcodec_get_name(as->codecpar->codec_id); name != nullptr) {
            info.audio_codec = name;
        }
    }

    int64_t start_ns = kNoPtsNs;
    for (const int idx : {info.video_stream_index, info.audio_stream_index}) {
        if (idx >= 0 && ctx->streams[idx]->start_time != AV_NOPTS_VALUE) {
            const int64_t ns = pts_to_ns(ctx->streams[idx]->start_time, ctx->streams[idx]->time_base);
            start_ns = start_ns == kNoPtsNs ? ns : std::min(start_ns, ns);
        }
    }
    info.start_ns = start_ns == kNoPtsNs ? 0 : start_ns;

    // Parse MKV/MP4 chapters sorted by start_ns.
    info.chapters.reserve(ctx->nb_chapters);
    for (unsigned i = 0; i < ctx->nb_chapters; ++i) {
        const AVChapter* ch = ctx->chapters[i];
        if (ch == nullptr) {
            continue;
        }
        ChapterInfo ci{};
        ci.start_ns = pts_to_ns(ch->start, ch->time_base);
        ci.end_ns = pts_to_ns(ch->end, ch->time_base);
        ci.title = dict_get(ch->metadata, "title");
        if (ci.title.empty()) {
            ci.title = "Chapter " + std::to_string(i + 1);
        }
        info.chapters.push_back(std::move(ci));
    }
    std::sort(info.chapters.begin(),
              info.chapters.end(),
              [](const ChapterInfo& a, const ChapterInfo& b) { return a.start_ns < b.start_ns; });

    fmt_ctx_ = std::move(ctx);
    info_ = std::move(info);
    active_audio_stream_.store(info_.audio_stream_index, std::memory_order_release);
    active_subtitle_stream_.store(info_.subtitle_stream_index, std::memory_order_release);
    seek_epoch_.store(0, std::memory_order_release);

    core::Logger::info("demux", "opened local media source");
    return info_;
}

void MediaSource::close() noexcept {
    fmt_ctx_.reset();
    info_ = MediaInfo{};
    active_audio_stream_.store(-1, std::memory_order_release);
    active_subtitle_stream_.store(-1, std::memory_order_release);
    seek_epoch_.store(0, std::memory_order_release);
}

core::Result<AVPacketPtr> MediaSource::read_packet() {
    if (!fmt_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "MediaSource is not open"};
    }

    AVPacketPtr pkt = make_av_packet();
    if (!pkt) {
        return core::Error{core::ErrorCode::OutOfMemory, "av_packet_alloc failed"};
    }

    const int ret = av_read_frame(fmt_ctx_.get(), pkt.get());
    if (ret < 0) {
        return ffmpeg_error(ret, "av_read_frame failed");
    }

    return pkt;
}

core::Result<void> MediaSource::seek_ns(int64_t target_ns) {
    if (!fmt_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "MediaSource is not open"};
    }

    const int64_t clamped_ns = std::max<int64_t>(0, target_ns);
    const int64_t target_av_time = clamped_ns / (1'000'000'000LL / AV_TIME_BASE);

    const int ret = av_seek_frame(fmt_ctx_.get(), -1, target_av_time, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        return ffmpeg_error(ret, "av_seek_frame failed");
    }

    seek_epoch_.fetch_add(1, std::memory_order_acq_rel);
    return core::Result<void>::ok();
}

core::Result<int> MediaSource::select_audio_track(int32_t track_index) noexcept {
    if (!fmt_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "MediaSource is not open"};
    }
    if (track_index < 0 || static_cast<size_t>(track_index) >= info_.audio_tracks.size()) {
        return core::Error{core::ErrorCode::InvalidArgument, "audio track index out of range"};
    }
    const int stream_idx = info_.audio_tracks[static_cast<size_t>(track_index)].stream_index;
    active_audio_stream_.store(stream_idx, std::memory_order_release);
    return stream_idx;
}

core::Result<int> MediaSource::select_subtitle_track(int32_t track_index) noexcept {
    if (!fmt_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "MediaSource is not open"};
    }
    if (track_index < 0) {
        active_subtitle_stream_.store(-1, std::memory_order_release);
        return -1;
    }
    if (static_cast<size_t>(track_index) >= info_.subtitle_tracks.size()) {
        return core::Error{core::ErrorCode::InvalidArgument, "subtitle track index out of range"};
    }
    const int stream_idx = info_.subtitle_tracks[static_cast<size_t>(track_index)].stream_index;
    active_subtitle_stream_.store(stream_idx, std::memory_order_release);
    return stream_idx;
}

int32_t MediaSource::chapter_index_at(int64_t pts_ns) const noexcept {
    if (info_.chapters.empty()) {
        return -1;
    }
    int32_t found = 0;
    for (size_t i = 0; i < info_.chapters.size(); ++i) {
        if (pts_ns >= info_.chapters[i].start_ns) {
            found = static_cast<int32_t>(i);
        } else {
            break;
        }
    }
    return found;
}

const AVStream* MediaSource::stream_at(int stream_index) const noexcept {
    if (!fmt_ctx_ || stream_index < 0 ||
        static_cast<unsigned>(stream_index) >= fmt_ctx_->nb_streams) {
        return nullptr;
    }
    return fmt_ctx_->streams[stream_index];
}

const AVStream* MediaSource::video_stream() const noexcept {
    return stream_at(info_.video_stream_index);
}

const AVStream* MediaSource::audio_stream() const noexcept {
    return stream_at(audio_stream_index());
}

const AVStream* MediaSource::subtitle_stream() const noexcept {
    return stream_at(subtitle_stream_index());
}

} // namespace koyuki::demux
