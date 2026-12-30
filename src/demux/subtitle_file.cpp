#include "demux/subtitle_file.hpp"

#include "demux/ffmpeg_raii.hpp"

#include <algorithm>
#include <array>

namespace koyuki::demux {

bool is_valid_utf8(std::string_view text) noexcept {
    for (size_t i = 0; i < text.size();) {
        const auto lead = static_cast<uint8_t>(text[i]);
        size_t length = 0;
        uint32_t code = 0;
        uint32_t lowest = 0;
        if (lead < 0x80) {
            ++i;
            continue;
        }
        if ((lead & 0xE0U) == 0xC0U) {
            length = 2;
            code = lead & 0x1FU;
            lowest = 0x80;
        } else if ((lead & 0xF0U) == 0xE0U) {
            length = 3;
            code = lead & 0x0FU;
            lowest = 0x800;
        } else if ((lead & 0xF8U) == 0xF0U) {
            length = 4;
            code = lead & 0x07U;
            lowest = 0x10000;
        } else {
            return false;
        }
        if (i + length > text.size()) {
            return false;
        }
        for (size_t k = 1; k < length; ++k) {
            const auto next = static_cast<uint8_t>(text[i + k]);
            if ((next & 0xC0U) != 0x80U) {
                return false;
            }
            code = (code << 6U) | (next & 0x3FU);
        }
        if (code < lowest || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
            return false;
        }
        i += length;
    }
    return true;
}

std::string windows_1252_to_utf8(std::string_view text) {
    // 0x80 to 0x9F; everything else has the same number in Unicode.
    static constexpr std::array<uint16_t, 32> kSpecial = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
    std::string out;
    out.reserve(text.size() + text.size() / 8);
    for (const char c : text) {
        const auto byte = static_cast<uint8_t>(c);
        const uint32_t code =
            byte >= 0x80 && byte < 0xA0 ? kSpecial[byte - 0x80U] : static_cast<uint32_t>(byte);
        if (code < 0x80) {
            out += c;
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0U | (code >> 6U));
            out += static_cast<char>(0x80U | (code & 0x3FU));
        } else {
            out += static_cast<char>(0xE0U | (code >> 12U));
            out += static_cast<char>(0x80U | ((code >> 6U) & 0x3FU));
            out += static_cast<char>(0x80U | (code & 0x3FU));
        }
    }
    return out;
}

core::Result<SubtitleFile> read_subtitle_file(std::string_view utf8_path) {
    const std::string path(utf8_path);
    AVFormatContext* raw = nullptr;
    if (avformat_open_input(&raw, path.c_str(), nullptr, nullptr) < 0) {
        return core::Error{core::ErrorCode::IoError, "the subtitle file cannot be read"};
    }
    const AVFormatContextPtr format(raw);

    // Video files can contain subtitles too, but reading all of one takes far too long.
    const AVCodecParameters* codec =
        format->nb_streams == 1 ? format->streams[0]->codecpar : nullptr;
    const AVCodecID id = codec != nullptr ? codec->codec_id : AV_CODEC_ID_NONE;
    const bool is_ass = id == AV_CODEC_ID_ASS || id == AV_CODEC_ID_SSA;
    if (!is_ass && id != AV_CODEC_ID_SUBRIP && id != AV_CODEC_ID_WEBVTT && id != AV_CODEC_ID_TEXT) {
        return core::Error{core::ErrorCode::Unsupported, "this is not a subtitle file"};
    }

    SubtitleFile file{};
    file.is_ass = is_ass;
    file.codec = avcodec_get_name(id);
    if (is_ass && codec->extradata != nullptr && codec->extradata_size > 0) {
        file.header.assign(reinterpret_cast<const char*>(codec->extradata),
                           static_cast<size_t>(codec->extradata_size));
        // Extradata may carry its terminator along.
        file.header.erase(std::find(file.header.begin(), file.header.end(), '\0'),
                          file.header.end());
    }

    const AVPacketPtr packet = make_av_packet();
    if (!packet) {
        return core::Error{core::ErrorCode::OutOfMemory, "av_packet_alloc failed"};
    }
    const AVRational time_base = format->streams[0]->time_base;
    bool valid = is_valid_utf8(file.header);
    while (av_read_frame(format.get(), packet.get()) >= 0) {
        if (packet->size > 0 && packet->pts != AV_NOPTS_VALUE) {
            SubtitleEvent event{};
            event.start_ns = pts_to_ns(packet->pts, time_base);
            event.duration_ns = packet->duration > 0 ? pts_to_ns(packet->duration, time_base) : 0;
            event.payload.assign(reinterpret_cast<const char*>(packet->data),
                                 static_cast<size_t>(packet->size));
            valid = valid && is_valid_utf8(event.payload);
            file.events.push_back(std::move(event));
        }
        av_packet_unref(packet.get());
    }
    if (file.events.empty()) {
        return core::Error{core::ErrorCode::Unsupported, "there are no subtitles in this file"};
    }
    if (!valid) {
        file.header = windows_1252_to_utf8(file.header);
        for (SubtitleEvent& event : file.events) {
            event.payload = windows_1252_to_utf8(event.payload);
        }
    }
    return file;
}

} // namespace koyuki::demux
