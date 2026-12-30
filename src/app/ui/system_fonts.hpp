#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

namespace koyuki::app::ui {

struct FontFile {
    std::filesystem::path path{};
    int index{0}; // Face inside a .ttc collection
};

struct SystemFonts {
    // The interface font first, then fonts that add Japanese, Korean and Chinese characters.
    std::vector<FontFile> text{};
    // Heavier version for large headings. Empty when there is none.
    std::vector<FontFile> heading{};
};

// Fonts installed on this computer. Only files that exist are returned.
[[nodiscard]] SystemFonts find_system_fonts();

// Read-only view of a file. The system loads only the parts that are used, which keeps the
// memory cost of a 20 MB font close to nothing.
class MappedFile {
public:
    MappedFile() noexcept = default;
    explicit MappedFile(const std::filesystem::path& path) noexcept;
    ~MappedFile() noexcept;

    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    // Empty when the file could not be opened.
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return {data_, size_}; }

private:
    const std::byte* data_{nullptr};
    size_t size_{0};
};

} // namespace koyuki::app::ui
