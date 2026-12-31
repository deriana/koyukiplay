#include "app/ui/icons.hpp"

#include "app/ui/theme.hpp"
#include "app/ui/vector_path.hpp"

#include <array>

namespace koyuki::app::ui {

namespace {

struct IconShape {
    VectorPath lines;
    VectorPath solid;
};

// Same order as Icon.
[[nodiscard]] const std::array<IconShape, static_cast<size_t>(Icon::Count)>& icon_shapes() {
    static const std::array<IconShape, static_cast<size_t>(Icon::Count)> shapes = {{
        /* Play */ {VectorPath("M8.5 6.3V17.7L17.8 12Z"), VectorPath("M8.5 6.3V17.7L17.8 12Z")},
        /* Pause */ {VectorPath(""), VectorPath("M7 6.5H10V17.5H7ZM14 6.5H17V17.5H14Z")},
        /* Replay */
        {VectorPath("M6.2 8.8A7 7 0 1 1 5 12.8M5.6 4.8V9.2H10"), VectorPath("")},
        /* Stop */ {VectorPath("M7.5 7.5H16.5V16.5H7.5Z"), VectorPath("M7.5 7.5H16.5V16.5H7.5Z")},
        /* Previous */ {VectorPath("M18 6.5V17.5L9.5 12ZM6.5 6.5V17.5"), VectorPath("")},
        /* Next */ {VectorPath("M6 6.5V17.5L14.5 12ZM17.5 6.5V17.5"), VectorPath("")},
        /* VolumeHigh */
        {VectorPath("M4.5 9.5V14.5H8L12.5 18.5V5.5L8 9.5ZM16 9A4.5 4.5 0 0 1 16 15M18.5 6.5A8 8 0 "
                    "0 1 18.5 17.5"),
         VectorPath("")},
        /* VolumeLow */
        {VectorPath("M4.5 9.5V14.5H8L12.5 18.5V5.5L8 9.5ZM16 9A4.5 4.5 0 0 1 16 15"),
         VectorPath("")},
        /* VolumeMuted */
        {VectorPath("M4.5 9.5V14.5H8L12.5 18.5V5.5L8 9.5ZM16 9.7L20.5 14.3M20.5 9.7L16 14.3"),
         VectorPath("")},
        /* Subtitles */
        {VectorPath("M6 5.5H18A2.5 2.5 0 0 1 20.5 8V16A2.5 2.5 0 0 1 18 18.5H6A2.5 2.5 0 0 1 3.5 "
                    "16V8A2.5 2.5 0 0 1 6 5.5ZM7 14.5H11M14 14.5H17M7 11H9M12 11H17"),
         VectorPath("")},
        /* Settings */
        {VectorPath("M4 7.5H11.9M16.5 7.5H20M4 16.5H7.5M12.1 16.5H20M11.9 7.5A2.3 2.3 0 1 1 16.5 "
                    "7.5A2.3 2.3 0 1 1 11.9 7.5ZM7.5 16.5A2.3 2.3 0 1 1 12.1 16.5A2.3 2.3 0 1 1 "
                    "7.5 16.5Z"),
         VectorPath("")},
        /* Playlist */
        {VectorPath("M4.5 7H19.5M4.5 12H12.5M4.5 17H12.5M16 12.2V17.8L20.4 15Z"), VectorPath("")},
        /* Fullscreen */
        {VectorPath("M4.5 9V6.5A2 2 0 0 1 6.5 4.5H9M15 4.5H17.5A2 2 0 0 1 19.5 6.5V9M19.5 "
                    "15V17.5A2 2 0 0 1 17.5 19.5H15M9 19.5H6.5A2 2 0 0 1 4.5 17.5V15"),
         VectorPath("")},
        /* ExitFullscreen */
        {VectorPath("M9 4.5V7A2 2 0 0 1 7 9H4.5M19.5 9H17A2 2 0 0 1 15 7V4.5M15 19.5V17A2 2 0 0 1 "
                    "17 15H19.5M4.5 15H7A2 2 0 0 1 9 17V19.5"),
         VectorPath("")},
        /* Repeat */
        {VectorPath("M5 11V9.5A3 3 0 0 1 8 6.5H18.5M16 4L18.5 6.5L16 9M19 13V14.5A3 3 0 0 1 16 "
                    "17.5H5.5M8 15L5.5 17.5L8 20"),
         VectorPath("")},
        /* RepeatOne */
        {VectorPath("M5 11V9.5A3 3 0 0 1 8 6.5H18.5M16 4L18.5 6.5L16 9M19 13V14.5A3 3 0 0 1 16 "
                    "17.5H5.5M8 15L5.5 17.5L8 20M11 10.8L12.5 10V14"),
         VectorPath("")},
        /* Shuffle */
        {VectorPath("M4.5 7H7.5L15.5 17H19.5M4.5 17H7.5L9.6 14.4M13.4 9.6L15.5 7H19.5M17.5 5L19.5 "
                    "7L17.5 9M17.5 15L19.5 17L17.5 19"),
         VectorPath("")},
        /* Close */ {VectorPath("M7 7L17 17M17 7L7 17"), VectorPath("")},
        /* Floating */
        {VectorPath("M9.5 18.5H6A2.5 2.5 0 0 1 3.5 16V8A2.5 2.5 0 0 1 6 5.5H18A2.5 2.5 0 0 1 20.5 "
                    "8V10M12.5 13H20.5V18.5H12.5Z"),
         VectorPath("M12.5 13H20.5V18.5H12.5Z")},
        /* Pin */
        {VectorPath("M8.5 4.5H15.5M9.8 4.5V10L7 13.8H17L14.2 10V4.5M12 13.8V19.8"),
         VectorPath("")},
    }};
    return shapes;
}

} // namespace

void draw_icon(ImDrawList& list, Icon icon, ImVec2 center, float size, ImU32 color) {
    const IconShape& shape = icon_shapes()[static_cast<size_t>(icon)];
    const float scale = size / 24.0f;
    const ImVec2 origin(center.x - size * 0.5f, center.y - size * 0.5f);
    shape.solid.fill(list, origin, scale, color);
    shape.lines.stroke(list, origin, scale, color, 1.8f * scale);
}

void draw_logo(ImDrawList& list, ImVec2 top_left, float size) {
    // assets/logo/koyukiplay.svg
    static const VectorPath tile("M72 8H184A64 64 0 0 1 248 72V184A64 64 0 0 1 184 248H28A20 20 0 "
                                 "0 1 8 228V72A64 64 0 0 1 72 8Z");
    static const VectorPath rabbit(
        "M128 96.22C131.98 96.22 135.83 96.42 139.55 96.82L145.64 58.39A20.46 20.46 0 0 1 186.06 "
        "64.79L178.74 110.98C195 122.71 204.26 140.57 204.26 161.32C204.26 200.38 170.78 220.84 "
        "128 220.84C85.22 220.84 51.74 200.38 51.74 161.32C51.74 140.57 61 122.71 77.26 "
        "110.98L69.94 64.79A20.46 20.46 0 0 1 110.36 58.39L116.45 96.82C120.17 96.42 124.02 96.22 "
        "128 96.22Z");
    static const VectorPath play("M151.01 156.6A7.6 7.6 0 0 1 151.01 169.76L113.82 191.23A7.6 7.6 "
                                 "0 0 1 102.43 184.65L102.42 141.71A7.6 7.6 0 0 1 113.82 135.13Z");
    static const VectorPath bow(
        "M168.26 96.94A8.56 8.56 0 0 1 164.17 111.2L145.07 115.93A8.56 8.56 0 0 1 134.79 "
        "105.26L140.19 86.41A8.56 8.56 0 0 1 154.56 82.81ZM180.74 115.95A8.56 8.56 0 0 1 184.83 "
        "101.69L203.93 96.97A8.56 8.56 0 0 1 214.21 107.63L208.81 126.49A8.56 8.56 0 0 1 194.44 "
        "130.09ZM166.43 99.68A7.49 7.49 0 0 1 175.69 94.55L179.8 95.73A7.49 7.49 0 0 1 184.93 "
        "104.99L182.57 113.21A7.49 7.49 0 0 1 173.31 118.35L169.2 117.17A7.49 7.49 0 0 1 164.07 "
        "107.91Z");

    const float scale = size / 256.0f;
    const auto at = [&](float x, float y) {
        return ImVec2(top_left.x + x * scale, top_left.y + y * scale);
    };
    const ImU32 cheeks = faded(IM_COL32(0xf3, 0xc9, 0xd2, 0xff));
    tile.fill(list, top_left, scale, faded(color::kAccent));
    rabbit.fill(list, top_left, scale, faded(IM_COL32_WHITE));
    list.AddEllipseFilled(at(79.64f, 178.06f), ImVec2(12.0f * scale, 8.4f * scale), cheeks);
    list.AddEllipseFilled(at(176.36f, 178.06f), ImVec2(12.0f * scale, 8.4f * scale), cheeks);
    play.fill(list, top_left, scale, faded(color::kOnAccent));
    bow.fill(list, top_left, scale, faded(IM_COL32(0x5b, 0x78, 0xb8, 0xff)));
}

void draw_tile(ImDrawList& list, ImVec2 min, ImVec2 max, float rounding, ImU32 color) {
    constexpr float kQuarter = IM_PI * 0.5f;
    const float sharp = rounding * 0.35f;
    list.PathArcTo(ImVec2(min.x + rounding, min.y + rounding), rounding, 2 * kQuarter, 3 * kQuarter);
    list.PathArcTo(ImVec2(max.x - rounding, min.y + rounding), rounding, 3 * kQuarter, 4 * kQuarter);
    list.PathArcTo(ImVec2(max.x - rounding, max.y - rounding), rounding, 0.0f, kQuarter);
    list.PathArcTo(ImVec2(min.x + sharp, max.y - sharp), sharp, kQuarter, 2 * kQuarter);
    list.PathFillConvex(color);
}

} // namespace koyuki::app::ui
