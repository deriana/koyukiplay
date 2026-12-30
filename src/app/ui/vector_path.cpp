#include "app/ui/vector_path.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <numbers>

namespace koyuki::app::ui {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    // The next command letter, or 0 when more numbers for the previous one follow.
    char command() {
        skip_separators();
        if (at_ < text_.size() && ((text_[at_] >= 'A' && text_[at_] <= 'Z') ||
                                   (text_[at_] >= 'a' && text_[at_] <= 'z'))) {
            return text_[at_++];
        }
        return 0;
    }
    float number() {
        skip_separators();
        float value = 0.0f;
        const char* begin = text_.data() + at_;
        const auto result = std::from_chars(begin, text_.data() + text_.size(), value);
        if (result.ec != std::errc{}) {
            at_ = text_.size(); // Malformed data ends the path.
            return 0.0f;
        }
        at_ += static_cast<size_t>(result.ptr - begin);
        return value;
    }
    [[nodiscard]] bool done() {
        skip_separators();
        return at_ >= text_.size();
    }

private:
    void skip_separators() {
        while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == ',')) {
            ++at_;
        }
    }

    std::string_view text_;
    size_t at_{0};
};

void add_cubic(std::vector<ImVec2>& out, ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d) {
    constexpr int kSteps = 16;
    for (int i = 1; i <= kSteps; ++i) {
        out.push_back(ImBezierCubicCalc(a, b, c, d, static_cast<float>(i) / kSteps));
    }
}

// Circular arc between two points (SVG implementation notes, F.6.5 with rx = ry and no rotation).
void add_arc(std::vector<ImVec2>& out, ImVec2 a, ImVec2 b, float radius, bool large, bool sweep) {
    const ImVec2 half((a.x - b.x) * 0.5f, (a.y - b.y) * 0.5f);
    const float distance2 = half.x * half.x + half.y * half.y;
    if (radius <= 0.0f || distance2 <= 0.0f) {
        out.push_back(b);
        return;
    }
    const float r2 = std::max(radius * radius, distance2);
    const float offset = std::sqrt((r2 - distance2) / distance2) * (large == sweep ? -1.0f : 1.0f);
    const ImVec2 center((a.x + b.x) * 0.5f + offset * half.y, (a.y + b.y) * 0.5f - offset * half.x);
    const float start = std::atan2(a.y - center.y, a.x - center.x);
    float turn = std::atan2(b.y - center.y, b.x - center.x) - start;
    if (sweep && turn < 0.0f) {
        turn += 2.0f * kPi;
    } else if (!sweep && turn > 0.0f) {
        turn -= 2.0f * kPi;
    }
    const int steps = std::max(2, static_cast<int>(std::ceil(std::abs(turn) / (kPi / 20.0f))));
    const float r = std::sqrt(r2);
    for (int i = 1; i < steps; ++i) {
        const float angle = start + turn * static_cast<float>(i) / static_cast<float>(steps);
        out.emplace_back(center.x + r * std::cos(angle), center.y + r * std::sin(angle));
    }
    out.push_back(b);
}

} // namespace

VectorPath::VectorPath(std::string_view svg_path_data) {
    Reader in(svg_path_data);
    char command = 0;
    ImVec2 at(0.0f, 0.0f);
    while (!in.done()) {
        if (const char next = in.command(); next != 0) {
            command = next;
        } else if (command == 'M') {
            command = 'L'; // More pairs after a move are lines.
        } else if (command == 'm') {
            command = 'l';
        }
        const bool relative = command >= 'a';
        const ImVec2 base = relative ? at : ImVec2(0.0f, 0.0f);
        const auto point = [&in, base]() {
            const float x = in.number();
            const float y = in.number();
            return ImVec2(base.x + x, base.y + y);
        };

        const char kind = relative ? static_cast<char>(command - 'a' + 'A') : command;
        if (kind == 'M') {
            at = point();
            shapes_.push_back({{at}, false});
            continue;
        }
        if (shapes_.empty()) {
            return;
        }
        Shape& shape = shapes_.back();
        switch (kind) {
            case 'L':
                at = point();
                shape.points.push_back(at);
                break;
            case 'H':
                at.x = base.x + in.number();
                shape.points.push_back(at);
                break;
            case 'V':
                at.y = base.y + in.number();
                shape.points.push_back(at);
                break;
            case 'C': {
                const ImVec2 b = point();
                const ImVec2 c = point();
                const ImVec2 d = point();
                add_cubic(shape.points, at, b, c, d);
                at = d;
                break;
            }
            case 'A': {
                const float radius = in.number();
                (void)in.number(); // Second radius: only circles are used.
                (void)in.number(); // Rotation: meaningless for circles.
                const bool large = in.number() != 0.0f;
                const bool sweep = in.number() != 0.0f;
                const ImVec2 end = point();
                add_arc(shape.points, at, end, radius, large, sweep);
                at = end;
                break;
            }
            case 'Z':
                shape.closed = true;
                at = shape.points.front();
                break;
            default:
                return;
        }
    }
    for (Shape& shape : shapes_) {
        // A closed outline that returns to its start would have a zero-length edge.
        while (shape.closed && shape.points.size() > 2) {
            const ImVec2 gap(shape.points.back().x - shape.points.front().x,
                             shape.points.back().y - shape.points.front().y);
            if (gap.x * gap.x + gap.y * gap.y > 1e-6f) {
                break;
            }
            shape.points.pop_back();
        }
    }
}

void VectorPath::fill(ImDrawList& list, ImVec2 origin, float scale, ImU32 color) const {
    for (const Shape& shape : shapes_) {
        for (const ImVec2& p : shape.points) {
            list.PathLineTo(ImVec2(origin.x + p.x * scale, origin.y + p.y * scale));
        }
        list.PathFillConcave(color);
    }
}

void VectorPath::stroke(
    ImDrawList& list, ImVec2 origin, float scale, ImU32 color, float width) const {
    for (const Shape& shape : shapes_) {
        for (const ImVec2& p : shape.points) {
            list.PathLineTo(ImVec2(origin.x + p.x * scale, origin.y + p.y * scale));
        }
        list.PathStroke(color, width, shape.closed ? ImDrawFlags_Closed : ImDrawFlags_None);
        // Round ends. Only now, because circles use the same path buffer.
        if (!shape.closed && !shape.points.empty()) {
            for (const ImVec2& p : {shape.points.front(), shape.points.back()}) {
                list.AddCircleFilled(
                    ImVec2(origin.x + p.x * scale, origin.y + p.y * scale), width * 0.5f, color);
            }
        }
    }
}

} // namespace koyuki::app::ui
