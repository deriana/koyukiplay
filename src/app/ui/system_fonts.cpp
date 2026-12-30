#include "app/ui/system_fonts.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(KOYUKI_HAS_FONTCONFIG)
#include <fontconfig/fontconfig.h>
#endif
#endif

#include <array>
#include <system_error>
#include <utility>

namespace koyuki::app::ui {

namespace {

void add_if_present(std::vector<FontFile>& fonts, std::filesystem::path path, int index = 0) {
    std::error_code ignored;
    if (std::filesystem::is_regular_file(path, ignored)) {
        fonts.push_back({std::move(path), index});
    }
}

#if defined(KOYUKI_HAS_FONTCONFIG)
void add_match(std::vector<FontFile>& fonts, const char* query) {
    FcPattern* pattern = FcNameParse(reinterpret_cast<const FcChar8*>(query));
    if (pattern == nullptr) {
        return;
    }
    FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);
    FcResult result = FcResultNoMatch;
    if (FcPattern* match = FcFontMatch(nullptr, pattern, &result); match != nullptr) {
        FcChar8* file = nullptr;
        int index = 0;
        if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) {
            (void)FcPatternGetInteger(match, FC_INDEX, 0, &index);
            // The upper half of the index selects a variable font instance.
            add_if_present(fonts, reinterpret_cast<const char*>(file), index & 0xFFFF);
        }
        FcPatternDestroy(match);
    }
    FcPatternDestroy(pattern);
}
#endif

} // namespace

SystemFonts find_system_fonts() {
    SystemFonts fonts{};
#if defined(_WIN32)
    std::array<wchar_t, MAX_PATH> windows{};
    const UINT length =
        GetSystemWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    if (length == 0 || length >= windows.size()) {
        return fonts;
    }
    const std::filesystem::path dir = std::filesystem::path(windows.data()) / L"Fonts";
    for (const wchar_t* name :
         {L"segoeui.ttf", L"YuGothR.ttc", L"meiryo.ttc", L"malgun.ttf", L"msyh.ttc"}) {
        add_if_present(fonts.text, dir / name);
    }
    add_if_present(fonts.heading, dir / L"seguisb.ttf");
#elif defined(KOYUKI_HAS_FONTCONFIG)
    if (FcInit() == FcTrue) {
        for (const char* query : {"sans-serif",
                                  "sans-serif:lang=ja",
                                  "sans-serif:lang=ko",
                                  "sans-serif:lang=zh-cn"}) {
            add_match(fonts.text, query);
        }
        add_match(fonts.heading, "sans-serif:semibold");
    }
#endif
    return fonts;
}

MappedFile::MappedFile(const std::filesystem::path& path) noexcept {
#if defined(_WIN32)
    const HANDLE file = CreateFileW(path.c_str(),
                                    GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr,
                                    OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) != 0 && size.QuadPart > 0) {
        if (const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
            mapping != nullptr) {
            // The view keeps the mapping and the file open by itself.
            data_ = static_cast<const std::byte*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
            size_ = data_ != nullptr ? static_cast<size_t>(size.QuadPart) : 0;
            CloseHandle(mapping);
        }
    }
    CloseHandle(file);
#else
    const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        return;
    }
    struct stat info {};
    if (::fstat(file, &info) == 0 && info.st_size > 0) {
        const auto size = static_cast<size_t>(info.st_size);
        if (void* view = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, file, 0);
            view != MAP_FAILED) {
            data_ = static_cast<const std::byte*>(view);
            size_ = size;
        }
    }
    ::close(file);
#endif
}

MappedFile::~MappedFile() noexcept {
    if (data_ == nullptr) {
        return;
    }
#if defined(_WIN32)
    UnmapViewOfFile(data_);
#else
    ::munmap(const_cast<std::byte*>(data_), size_);
#endif
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)) {}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    std::swap(data_, other.data_);
    std::swap(size_, other.size_);
    return *this;
}

} // namespace koyuki::app::ui
