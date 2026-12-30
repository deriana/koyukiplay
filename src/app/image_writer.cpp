#include "app/image_writer.hpp"

#include "app/utf8_path.hpp"
#include "demux/ffmpeg_raii.hpp"

#include <fstream>

namespace koyuki::app {

core::Result<void> write_png(std::string_view utf8_path,
                             std::span<const uint8_t> rgba,
                             uint32_t width,
                             uint32_t height) {
    const size_t pixels = static_cast<size_t>(width) * height;
    if (pixels == 0 || rgba.size() < pixels * 4U) {
        return core::Error{core::ErrorCode::InvalidArgument, "no pixels to write"};
    }
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_PNG);
    if (codec == nullptr) {
        return core::Error{core::ErrorCode::Unsupported, "this FFmpeg has no PNG encoder"};
    }

    demux::AVCodecContextPtr encoder(avcodec_alloc_context3(codec));
    demux::AVFramePtr frame = demux::make_av_frame();
    demux::AVPacketPtr packet = demux::make_av_packet();
    if (!encoder || !frame || !packet) {
        return core::Error{core::ErrorCode::OutOfMemory, "PNG encoder allocation failed"};
    }
    encoder->width = static_cast<int>(width);
    encoder->height = static_cast<int>(height);
    encoder->pix_fmt = AV_PIX_FMT_RGB24;
    encoder->time_base = AVRational{1, 1};
    if (const int ret = avcodec_open2(encoder.get(), codec, nullptr); ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_open2 failed for PNG");
    }

    frame->format = AV_PIX_FMT_RGB24;
    frame->width = encoder->width;
    frame->height = encoder->height;
    if (const int ret = av_frame_get_buffer(frame.get(), 0); ret < 0) {
        return demux::ffmpeg_error(ret, "av_frame_get_buffer failed for PNG");
    }
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* src = rgba.data() + static_cast<size_t>(y) * width * 4U;
        uint8_t* dst = frame->data[0] + static_cast<ptrdiff_t>(y) * frame->linesize[0];
        for (uint32_t x = 0; x < width; ++x, src += 4, dst += 3) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
        }
    }

    int ret = avcodec_send_frame(encoder.get(), frame.get());
    if (ret >= 0) {
        ret = avcodec_send_frame(encoder.get(), nullptr);
    }
    if (ret >= 0) {
        ret = avcodec_receive_packet(encoder.get(), packet.get());
    }
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "PNG encoding failed");
    }

    std::ofstream file(path_from_utf8(utf8_path), std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(packet->data), packet->size);
    file.close();
    if (!file) {
        return core::Error{core::ErrorCode::IoError, "the picture could not be written"};
    }
    return core::Result<void>::ok();
}

} // namespace koyuki::app
