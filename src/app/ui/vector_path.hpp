#pragma once

#include "app/ui/imgui_include.hpp"

#include <string_view>
#include <vector>

namespace koyuki::app::ui {

// The path data of an SVG <path>, turned into lines once and drawn at any size. Understands
// M L H V C A Z, absolute and relative.
class VectorPath {
public:
    explicit VectorPath(std::string_view svg_path_data);

    // `origin` is where the (0, 0) of the drawing goes; `scale` converts its units to pixels.
    void fill(ImDrawList& list, ImVec2 origin, float scale, ImU32 color) const;
    void stroke(ImDrawList& list, ImVec2 origin, float scale, ImU32 color, float width) const;

private:
    struct Shape {
        std::vector<ImVec2> points{};
        bool closed{false};
    };
    std::vector<Shape> shapes_{};
};

} // namespace koyuki::app::ui
