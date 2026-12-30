#pragma once

#include "core/result.hpp"

#include <filesystem>
#include <string_view>

namespace koyuki::app {

// "Open with" in the file manager of Windows. Everything goes below HKEY_CURRENT_USER\<root>, so
// no administrator rights are needed, and no file type changes hands: Windows only lists the
// player as a choice. Linux uses packaging/linux/koyukiplay.desktop instead.
inline constexpr std::wstring_view kRegistryRoot = L"Software";

[[nodiscard]] constexpr bool can_register_file_types() noexcept {
#if defined(_WIN32)
    return true;
#else
    return false;
#endif
}

[[nodiscard]] core::Result<void> register_file_types(const std::filesystem::path& executable,
                                                     std::wstring_view root = kRegistryRoot);
[[nodiscard]] core::Result<void> unregister_file_types(std::wstring_view root = kRegistryRoot);

// Path of the running program.
[[nodiscard]] std::filesystem::path current_executable();

} // namespace koyuki::app
