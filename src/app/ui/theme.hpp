#pragma once

#include "app/ui/imgui_include.hpp"
#include "app/ui/system_fonts.hpp"

#include <vector>

namespace koyuki::app::ui {

// The Sky palette of Koyuki Shell with the light blue of the KoyukiPlay logo as accent.
namespace color {
inline constexpr ImU32 kBackground = IM_COL32(0x22, 0x30, 0x3f, 0xff);
inline constexpr ImU32 kBackgroundGlow = IM_COL32(0x33, 0x47, 0x5a, 0xff);
inline constexpr ImU32 kShade = IM_COL32(0x16, 0x20, 0x2b, 0xff);
inline constexpr ImU32 kPanel = IM_COL32(0x26, 0x37, 0x46, 0xff);
inline constexpr ImU32 kSelected = IM_COL32(0x3f, 0x57, 0x6b, 0xff);
inline constexpr ImU32 kBorder = IM_COL32(0x46, 0x5a, 0x6e, 0xff);
inline constexpr ImU32 kAccent = IM_COL32(0xa9, 0xcb, 0xee, 0xff);
inline constexpr ImU32 kAccentHover = IM_COL32(0xc3, 0xdc, 0xf6, 0xff);
inline constexpr ImU32 kOnAccent = IM_COL32(0x22, 0x30, 0x3f, 0xff);
inline constexpr ImU32 kText = IM_COL32(0xf4, 0xf7, 0xfb, 0xff);
inline constexpr ImU32 kDim = IM_COL32(0xa0, 0xb1, 0xc2, 0xff);
inline constexpr ImU32 kWarning = IM_COL32(0xf3, 0xc9, 0xd2, 0xff);
} // namespace color

inline constexpr float kTextSize = 18.0f;
inline constexpr float kSmallTextSize = 16.0f;

// `rgb` with its own alpha multiplied by `alpha` and by the current ImGui style alpha.
[[nodiscard]] ImU32 faded(ImU32 rgb, float alpha = 1.0f) noexcept;

// Converts a length designed for a 100 % display to the current display.
[[nodiscard]] float px(float length) noexcept;
[[nodiscard]] inline ImVec2 px(float x, float y) noexcept { return {px(x), px(y)}; }

// Owns the font files for as long as ImGui reads from them.
class Theme {
public:
    // Call once after the ImGui context exists.
    void load_fonts();
    // Sets every colour and size. Call again when the display scale changes.
    void apply(float scale);

    [[nodiscard]] ImFont* heading_font() const noexcept { return heading_; }

private:
    ImFont* add_fonts(const std::vector<FontFile>& files);

    std::vector<MappedFile> files_{};
    ImFont* heading_{nullptr};
};

} // namespace koyuki::app::ui
