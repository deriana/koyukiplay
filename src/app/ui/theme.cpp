#include "app/ui/theme.hpp"

#include "core/logger.hpp"

#include <algorithm>
#include <limits>

namespace koyuki::app::ui {

namespace {

float g_scale = 1.0f;

} // namespace

ImU32 faded(ImU32 rgb, float alpha) noexcept {
    const float base = static_cast<float>((rgb >> IM_COL32_A_SHIFT) & 0xFFU);
    const float result = base * std::clamp(alpha, 0.0f, 1.0f) * ImGui::GetStyle().Alpha;
    return (rgb & ~IM_COL32_A_MASK) | (static_cast<ImU32>(result + 0.5f) << IM_COL32_A_SHIFT);
}

float px(float length) noexcept {
    return length * g_scale;
}

ImFont* Theme::add_fonts(const std::vector<FontFile>& files) {
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    ImFont* font = nullptr;
    for (const FontFile& file : files) {
        MappedFile mapped(file.path);
        const auto bytes = mapped.bytes();
        if (bytes.empty() || bytes.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
            continue;
        }
        ImFontConfig config{};
        config.FontDataOwnedByAtlas = false;
        config.FontNo = static_cast<ImU32>(file.index);
        config.MergeMode = font != nullptr;
        ImFont* added = atlas.AddFontFromMemoryTTF(const_cast<std::byte*>(bytes.data()),
                                                   static_cast<int>(bytes.size()),
                                                   kTextSize,
                                                   &config);
        if (added != nullptr) {
            font = added;
            files_.push_back(std::move(mapped));
        }
    }
    return font;
}

void Theme::load_fonts() {
    const SystemFonts fonts = find_system_fonts();
    if (add_fonts(fonts.text) == nullptr) {
        core::Logger::warn("ui", "no system font found; only Latin letters can be shown");
        ImGui::GetIO().Fonts->AddFontDefaultVector();
    }
    heading_ = add_fonts(fonts.heading);
}

void Theme::apply(float scale) {
    g_scale = std::clamp(scale, 0.5f, 4.0f);

    ImGuiStyle style{};
    style.FontSizeBase = kTextSize;
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.WindowRounding = 12.0f;
    style.WindowBorderSize = 1.0f;
    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.PopupRounding = 12.0f;
    style.PopupBorderSize = 1.0f;
    style.ChildRounding = 8.0f;
    style.FramePadding = ImVec2(12.0f, 6.0f);
    style.FrameRounding = 7.0f;
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.ScrollbarSize = 10.0f;
    style.ScrollbarRounding = 5.0f;
    style.GrabMinSize = 14.0f;
    style.GrabRounding = 7.0f;
    style.TabRounding = 7.0f;
    style.DisabledAlpha = 0.45f;
    style.ScaleAllSizes(g_scale);
    style.WindowBorderSize = std::max(1.0f, static_cast<float>(static_cast<int>(g_scale)));
    style.PopupBorderSize = style.WindowBorderSize;
    style.FontScaleDpi = g_scale;

    const auto set = [&style](ImGuiCol target, ImU32 value, float alpha = 1.0f) {
        ImVec4 result = ImGui::ColorConvertU32ToFloat4(value);
        result.w *= alpha;
        style.Colors[target] = result;
    };
    ImGui::StyleColorsDark(&style);
    set(ImGuiCol_Text, color::kText);
    set(ImGuiCol_TextDisabled, color::kDim);
    set(ImGuiCol_WindowBg, color::kPanel, 0.97f);
    set(ImGuiCol_ChildBg, color::kPanel, 0.0f);
    set(ImGuiCol_PopupBg, color::kPanel, 0.97f);
    set(ImGuiCol_Border, color::kBorder);
    set(ImGuiCol_FrameBg, color::kBackground);
    set(ImGuiCol_FrameBgHovered, color::kSelected, 0.6f);
    set(ImGuiCol_FrameBgActive, color::kSelected);
    set(ImGuiCol_TitleBg, color::kPanel);
    set(ImGuiCol_TitleBgActive, color::kPanel);
    set(ImGuiCol_TitleBgCollapsed, color::kPanel);
    set(ImGuiCol_MenuBarBg, color::kShade, 0.92f);
    set(ImGuiCol_ScrollbarBg, color::kPanel, 0.0f);
    set(ImGuiCol_ScrollbarGrab, color::kBorder);
    set(ImGuiCol_ScrollbarGrabHovered, color::kDim, 0.7f);
    set(ImGuiCol_ScrollbarGrabActive, color::kDim);
    set(ImGuiCol_CheckMark, color::kAccent);
    set(ImGuiCol_SliderGrab, color::kAccent);
    set(ImGuiCol_SliderGrabActive, color::kAccentHover);
    set(ImGuiCol_Button, color::kSelected);
    set(ImGuiCol_ButtonHovered, color::kBorder);
    set(ImGuiCol_ButtonActive, color::kSelected, 0.8f);
    set(ImGuiCol_Header, color::kSelected, 0.8f);
    set(ImGuiCol_HeaderHovered, color::kSelected);
    set(ImGuiCol_HeaderActive, color::kBorder);
    set(ImGuiCol_Separator, color::kBorder);
    set(ImGuiCol_Tab, color::kPanel);
    set(ImGuiCol_TabHovered, color::kSelected);
    set(ImGuiCol_TabSelected, color::kSelected);
    set(ImGuiCol_TabSelectedOverline, color::kAccent, 0.0f);
    set(ImGuiCol_PlotHistogram, color::kAccent);
    set(ImGuiCol_TextSelectedBg, color::kAccent, 0.35f);
    set(ImGuiCol_NavCursor, color::kAccent);
    set(ImGuiCol_ModalWindowDimBg, color::kShade, 0.5f);

    const float alpha = ImGui::GetStyle().Alpha;
    ImGui::GetStyle() = style;
    ImGui::GetStyle().Alpha = alpha;
}

} // namespace koyuki::app::ui
