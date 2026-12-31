#include "subtitles/ass_renderer.hpp"

#include "core/logger.hpp"
#include "subtitles/text_subtitle.hpp"

extern "C" {
#include <ass/ass.h>
}

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace koyuki::sub {

namespace {

struct AssLibraryDeleter {
    void operator()(ASS_Library* lib) const noexcept {
        if (lib != nullptr) {
            ass_library_done(lib);
        }
    }
};

struct AssRendererDeleter {
    void operator()(ASS_Renderer* ren) const noexcept {
        if (ren != nullptr) {
            ass_renderer_done(ren);
        }
    }
};

struct AssTrackDeleter {
    void operator()(ASS_Track* trk) const noexcept {
        if (trk != nullptr) {
            ass_free_track(trk);
        }
    }
};

using AssLibraryPtr = std::unique_ptr<ASS_Library, AssLibraryDeleter>;
using AssRendererPtr = std::unique_ptr<ASS_Renderer, AssRendererDeleter>;
using AssTrackPtr = std::unique_ptr<ASS_Track, AssTrackDeleter>;

void ass_message_callback(int level, const char* fmt, va_list args, void* /*data*/) {
    // Only forward libass errors (level <= 1) to avoid spamming stdout/stderr during fansub playback.
    if (level > 1 || fmt == nullptr) {
        return;
    }
    char buf[512]{};
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    core::Logger::warn("sub.libass", buf);
}

// Default style for plain-text tracks. PlayResY is fixed so the text covers the same share of the
// picture for every video resolution; PlayResX follows the video aspect to avoid stretching.
[[nodiscard]] std::string make_default_ass_header(int video_width, int video_height) {
    constexpr int64_t kPlayResY = 1080;
    const int64_t play_res_x = (video_width > 0 && video_height > 0)
                                   ? std::max<int64_t>(1, kPlayResY * video_width / video_height)
                                   : 1920;

    std::string header = "[Script Info]\n"
                         "ScriptType: v4.00+\n"
                         "PlayResX: ";
    header += std::to_string(play_res_x);
    header += "\nPlayResY: ";
    header += std::to_string(kPlayResY);
    header +=
        "\nScaledBorderAndShadow: yes\n\n"
        "[V4+ Styles]\n"
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
        "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
        "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
        "Style: Default,Arial,54,&H00FFFFFF,&H0000FFFF,&H00101014,&H80000000,"
        "0,0,0,0,100,100,0,0,1,2.5,1.2,2,40,40,36,1\n\n"
        "[Events]\n"
        "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
    return header;
}

// Blends one libass glyph/bitmap layer onto premultiplied RGBA8 target buffer.
void composite_ass_image(const ASS_Image& img, SubtitleOverlay& dst) noexcept {
    if (img.w <= 0 || img.h <= 0 || img.bitmap == nullptr) {
        return;
    }

    const uint32_t r = (img.color >> 24U) & 0xFFU;
    const uint32_t g = (img.color >> 16U) & 0xFFU;
    const uint32_t b = (img.color >> 8U) & 0xFFU;
    const uint32_t base_alpha = 255U - (img.color & 0xFFU);
    if (base_alpha == 0) {
        return;
    }

    const int x0 = std::max(0, img.dst_x);
    const int y0 = std::max(0, img.dst_y);
    const int x1 = std::min(static_cast<int>(dst.width), img.dst_x + img.w);
    const int y1 = std::min(static_cast<int>(dst.height), img.dst_y + img.h);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    const int src_x_off = x0 - img.dst_x;
    const int src_y_off = y0 - img.dst_y;

    for (int y = y0; y < y1; ++y) {
        const uint8_t* src_row =
            img.bitmap + static_cast<size_t>(y - y0 + src_y_off) * static_cast<size_t>(img.stride) +
            static_cast<size_t>(src_x_off);
        uint8_t* dst_row =
            dst.rgba.data() +
            (static_cast<size_t>(y) * static_cast<size_t>(dst.width) + static_cast<size_t>(x0)) *
                4U;

        for (int x = 0; x < (x1 - x0); ++x) {
            const uint32_t cov = src_row[x];
            if (cov == 0) {
                continue;
            }
            const uint32_t src_a = (cov * base_alpha + 127U) / 255U;
            if (src_a == 0) {
                continue;
            }

            const uint32_t inv_a = 255U - src_a;
            const uint32_t src_r_pm = (r * src_a + 127U) / 255U;
            const uint32_t src_g_pm = (g * src_a + 127U) / 255U;
            const uint32_t src_b_pm = (b * src_a + 127U) / 255U;

            uint8_t* px = dst_row + static_cast<size_t>(x) * 4U;
            px[0] = static_cast<uint8_t>(std::min(255U, src_r_pm + (px[0] * inv_a + 127U) / 255U));
            px[1] = static_cast<uint8_t>(std::min(255U, src_g_pm + (px[1] * inv_a + 127U) / 255U));
            px[2] = static_cast<uint8_t>(std::min(255U, src_b_pm + (px[2] * inv_a + 127U) / 255U));
            px[3] = static_cast<uint8_t>(std::min(255U, src_a + (px[3] * inv_a + 127U) / 255U));
        }
    }
}

// libass before 0.17.2 takes char* here, although it only reads the text.
[[nodiscard]] char* ass_text(std::span<const uint8_t> bytes) noexcept {
    return const_cast<char*>(reinterpret_cast<const char*>(bytes.data()));
}

} // namespace

struct AssRenderer::Impl {
    AssLibraryPtr library{};
    AssRendererPtr renderer{};
    AssTrackPtr track{};

    bool is_ass_track{true};
    uint32_t frame_w{0};
    uint32_t frame_h{0};
    uint32_t srt_read_order{0};
    // Region of the caller's overlay that still holds pixels. It survives track changes so the
    // next render() erases what the previous track drew.
    DirtyRect prev_dirty{};
    bool had_content{false};
};

AssRenderer::AssRenderer() noexcept = default;

AssRenderer::~AssRenderer() noexcept {
    shutdown();
}

core::Result<void> AssRenderer::initialize() {
    shutdown();

    auto impl = std::make_unique<Impl>();
    impl->library.reset(ass_library_init());
    if (!impl->library) {
        return core::Error{core::ErrorCode::InternalError, "ass_library_init failed"};
    }

    ass_set_message_cb(impl->library.get(), &ass_message_callback, nullptr);
    ass_set_extract_fonts(impl->library.get(), 1);

    impl->renderer.reset(ass_renderer_init(impl->library.get()));
    if (!impl->renderer) {
        return core::Error{core::ErrorCode::InternalError, "ass_renderer_init failed"};
    }

    ass_set_fonts(impl->renderer.get(),
                  nullptr,
                  "sans-serif",
                  ASS_FONTPROVIDER_AUTODETECT,
                  nullptr,
                  1);

    impl_ = std::move(impl);
    return core::Result<void>::ok();
}

void AssRenderer::shutdown() noexcept {
    if (!impl_) {
        return;
    }
    impl_->track.reset();
    impl_->renderer.reset();
    impl_->library.reset();
    impl_.reset();
}

void AssRenderer::add_font(std::string_view name, std::span<const uint8_t> data) noexcept {
    if (!impl_ || !impl_->library || name.empty() || data.empty()) {
        return;
    }
    const std::string name_str(name);
    ass_add_font(impl_->library.get(),
                 name_str.c_str(),
                 reinterpret_cast<const char*>(data.data()),
                 static_cast<int>(data.size()));
}

core::Result<void> AssRenderer::open_track(std::span<const uint8_t> codec_private,
                                           bool is_ass,
                                           int video_width,
                                           int video_height) {
    if (!impl_ || !impl_->library || !impl_->renderer) {
        return core::Error{core::ErrorCode::NotInitialized, "AssRenderer is not initialized"};
    }

    clear_track();

    AssTrackPtr track(ass_new_track(impl_->library.get()));
    if (!track) {
        return core::Error{core::ErrorCode::OutOfMemory, "ass_new_track failed"};
    }

    if (is_ass && !codec_private.empty()) {
        ass_process_codec_private(track.get(),
                                  ass_text(codec_private),
                                  static_cast<int>(codec_private.size()));
    } else {
        std::string hdr = make_default_ass_header(video_width, video_height);
        ass_process_codec_private(track.get(), hdr.data(), static_cast<int>(hdr.size()));
    }

    if (video_width > 0 && video_height > 0) {
        ass_set_storage_size(impl_->renderer.get(), video_width, video_height);
    }

    impl_->track = std::move(track);
    impl_->is_ass_track = is_ass;
    impl_->srt_read_order = 0;
    return core::Result<void>::ok();
}

void AssRenderer::clear_track() noexcept {
    if (!impl_) {
        return;
    }
    impl_->track.reset();
}

void AssRenderer::flush_events() noexcept {
    if (!impl_ || !impl_->track) {
        return;
    }
    ass_flush_events(impl_->track.get());
    impl_->srt_read_order = 0;
}

void AssRenderer::process_packet(std::span<const uint8_t> payload,
                                 int64_t pts_ns,
                                 int64_t duration_ns) noexcept {
    if (!impl_ || !impl_->track || payload.empty()) {
        return;
    }

    const long long pts_ms = static_cast<long long>(pts_ns / 1'000'000LL);
    const long long dur_ms =
        duration_ns > 0 ? static_cast<long long>(duration_ns / 1'000'000LL) : 2500LL;

    if (impl_->is_ass_track) {
        const std::string_view text(reinterpret_cast<const char*>(payload.data()), payload.size());
        if (text.starts_with("Dialogue:")) {
            ass_process_data(impl_->track.get(),
                             ass_text(payload),
                             static_cast<int>(payload.size()));
        } else {
            ass_process_chunk(impl_->track.get(),
                              ass_text(payload),
                              static_cast<int>(payload.size()),
                              pts_ms,
                              dur_ms);
        }
        return;
    }

    // Convert plain SRT/UTF-8 subtitle packet into a Matroska-style ASS chunk.
    std::string chunk = std::to_string(impl_->srt_read_order++);
    chunk += ",0,Default,,0,0,0,,";
    chunk += plain_text_to_ass(
        std::string_view(reinterpret_cast<const char*>(payload.data()), payload.size()));

    ass_process_chunk(impl_->track.get(),
                      chunk.data(),
                      static_cast<int>(chunk.size()),
                      pts_ms,
                      dur_ms);
}

bool AssRenderer::render(int64_t pts_ns,
                         uint32_t frame_w,
                         uint32_t frame_h,
                         SubtitleOverlay& out_overlay) noexcept {
    if (!impl_ || !impl_->renderer || frame_w == 0 || frame_h == 0) {
        if (out_overlay.has_content) {
            out_overlay.has_content = false;
            ++out_overlay.generation;
            return true;
        }
        return false;
    }

    if (!impl_->track) {
        if (impl_->had_content || out_overlay.has_content) {
            impl_->had_content = false;
            out_overlay.has_content = false;
            ++out_overlay.generation;
            return true;
        }
        return false;
    }

    bool size_changed = false;
    if (impl_->frame_w != frame_w || impl_->frame_h != frame_h) {
        impl_->frame_w = frame_w;
        impl_->frame_h = frame_h;
        ass_set_frame_size(impl_->renderer.get(),
                           static_cast<int>(frame_w),
                           static_cast<int>(frame_h));
        out_overlay.ensure_size(frame_w, frame_h);
        impl_->prev_dirty = DirtyRect{0, 0, frame_w, frame_h};
        size_changed = true;
    } else if (out_overlay.width != frame_w || out_overlay.height != frame_h) {
        out_overlay.ensure_size(frame_w, frame_h);
        impl_->prev_dirty = DirtyRect{0, 0, frame_w, frame_h};
        size_changed = true;
    }

    int detect_change = 0;
    const long long now_ms = std::max<long long>(0LL, static_cast<long long>(pts_ns / 1'000'000LL));
    ASS_Image* img = ass_render_frame(impl_->renderer.get(), impl_->track.get(), now_ms, &detect_change);

    if (img == nullptr) {
        if (!impl_->had_content && !out_overlay.has_content) {
            return false;
        }
        // Clear previous dirty region so stale glyphs are removed cleanly.
        if (impl_->prev_dirty.width > 0 && impl_->prev_dirty.height > 0) {
            const uint32_t y_end = std::min(out_overlay.height, impl_->prev_dirty.y + impl_->prev_dirty.height);
            const uint32_t x_end = std::min(out_overlay.width, impl_->prev_dirty.x + impl_->prev_dirty.width);
            const size_t row_bytes = static_cast<size_t>(x_end - impl_->prev_dirty.x) * 4U;
            for (uint32_t y = impl_->prev_dirty.y; y < y_end; ++y) {
                std::memset(out_overlay.rgba.data() +
                                (static_cast<size_t>(y) * static_cast<size_t>(out_overlay.width) +
                                 static_cast<size_t>(impl_->prev_dirty.x)) *
                                    4U,
                            0,
                            row_bytes);
            }
        }
        impl_->had_content = false;
        impl_->prev_dirty = DirtyRect{};
        out_overlay.has_content = false;
        out_overlay.dirty = DirtyRect{};
        ++out_overlay.generation;
        return true;
    }

    if (detect_change == 0 && !size_changed && impl_->had_content) {
        return false;
    }

    // Clear only the previously occupied bounding box before rasterizing the new frame.
    if (impl_->prev_dirty.width > 0 && impl_->prev_dirty.height > 0) {
        const uint32_t y_end =
            std::min(out_overlay.height, impl_->prev_dirty.y + impl_->prev_dirty.height);
        const uint32_t x_end =
            std::min(out_overlay.width, impl_->prev_dirty.x + impl_->prev_dirty.width);
        if (x_end > impl_->prev_dirty.x && y_end > impl_->prev_dirty.y) {
            const size_t row_bytes = static_cast<size_t>(x_end - impl_->prev_dirty.x) * 4U;
            for (uint32_t y = impl_->prev_dirty.y; y < y_end; ++y) {
                std::memset(out_overlay.rgba.data() +
                                (static_cast<size_t>(y) * static_cast<size_t>(out_overlay.width) +
                                 static_cast<size_t>(impl_->prev_dirty.x)) *
                                    4U,
                            0,
                            row_bytes);
            }
        }
    }

    uint32_t min_x = frame_w;
    uint32_t min_y = frame_h;
    uint32_t max_x = 0;
    uint32_t max_y = 0;

    for (ASS_Image* cur = img; cur != nullptr; cur = cur->next) {
        if (cur->w <= 0 || cur->h <= 0) {
            continue;
        }
        const uint32_t x0 = static_cast<uint32_t>(std::max(0, cur->dst_x));
        const uint32_t y0 = static_cast<uint32_t>(std::max(0, cur->dst_y));
        const uint32_t x1 = static_cast<uint32_t>(std::min(static_cast<int>(frame_w), cur->dst_x + cur->w));
        const uint32_t y1 = static_cast<uint32_t>(std::min(static_cast<int>(frame_h), cur->dst_y + cur->h));
        if (x0 < x1 && y0 < y1) {
            min_x = std::min(min_x, x0);
            min_y = std::min(min_y, y0);
            max_x = std::max(max_x, x1);
            max_y = std::max(max_y, y1);
            composite_ass_image(*cur, out_overlay);
        }
    }

    if (max_x > min_x && max_y > min_y) {
        out_overlay.dirty = DirtyRect{min_x, min_y, max_x - min_x, max_y - min_y};
        out_overlay.has_content = true;
        impl_->prev_dirty = out_overlay.dirty;
        impl_->had_content = true;
    } else {
        out_overlay.dirty = DirtyRect{};
        out_overlay.has_content = false;
        impl_->prev_dirty = DirtyRect{};
        impl_->had_content = false;
    }

    ++out_overlay.generation;
    return true;
}

bool AssRenderer::is_initialized() const noexcept {
    return impl_ && impl_->library && impl_->renderer;
}

bool AssRenderer::has_track() const noexcept {
    return impl_ && impl_->track;
}

} // namespace koyuki::sub
