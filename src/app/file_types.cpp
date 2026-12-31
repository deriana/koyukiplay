#include "app/file_types.hpp"

#include "app/media_files.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <shlobj_core.h>
#endif

#include <algorithm>
#include <string>
#include <system_error>

namespace koyuki::app {

#if defined(_WIN32)

namespace {

constexpr const wchar_t* kProgId = L"KoyukiPlay.Media";
constexpr const wchar_t* kAppName = L"KoyukiPlay";

[[nodiscard]] core::Error registry_error(LSTATUS status) {
    return core::Error{core::ErrorCode::IoError, "the registry cannot be written", status};
}

[[nodiscard]] LSTATUS set_value(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER,
                           key.c_str(),
                           name,
                           REG_SZ,
                           value.c_str(),
                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

template <typename F> void for_each_extension(F&& f) {
    for (std::string_view list : {std::string_view(kVideoExtensions), std::string_view(kAudioExtensions)}) {
        while (!list.empty()) {
            const size_t end = std::min(list.find(';'), list.size());
            f(L"." + std::wstring(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(end)));
            list.remove_prefix(std::min(end + 1, list.size()));
        }
    }
}

void delete_tree(const std::wstring& key) {
    if (RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str()) == ERROR_SUCCESS) {
        (void)RegDeleteKeyW(HKEY_CURRENT_USER, key.c_str());
    }
}

} // namespace

core::Result<void> register_file_types(const std::filesystem::path& executable,
                                       std::wstring_view root) {
    const std::wstring base(root);
    const std::wstring classes = base + L"\\Classes\\";
    const std::wstring command = L"\"" + executable.wstring() + L"\" \"%1\"";
    const std::wstring prog_id = classes + kProgId;
    const std::wstring app = classes + L"Applications\\" + executable.filename().wstring();
    const std::wstring capabilities = base + L"\\KoyukiPlay\\Capabilities";

    LSTATUS status = ERROR_SUCCESS;
    const auto set = [&status](const std::wstring& key, const wchar_t* name, const std::wstring& value) {
        if (status == ERROR_SUCCESS) {
            status = set_value(key, name, value);
        }
    };
    set(prog_id, nullptr, L"Media file");
    set(prog_id + L"\\DefaultIcon", nullptr, executable.wstring() + L",0");
    set(prog_id + L"\\shell\\open\\command", nullptr, command);
    set(app, L"FriendlyAppName", kAppName);
    set(app + L"\\shell\\open\\command", nullptr, command);
    set(capabilities, L"ApplicationName", kAppName);
    set(capabilities, L"ApplicationDescription", L"Plays video and audio files");
    for_each_extension([&](const std::wstring& extension) {
        set(classes + extension + L"\\OpenWithProgids", kProgId, L"");
        set(app + L"\\SupportedTypes", extension.c_str(), L"");
        set(capabilities + L"\\FileAssociations", extension.c_str(), kProgId);
    });
    // Lists the player under Settings > Apps > Default apps.
    set(base + L"\\RegisteredApplications", kAppName, capabilities);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (status != ERROR_SUCCESS) {
        return registry_error(status);
    }
    return core::Result<void>::ok();
}

core::Result<void> unregister_file_types(std::wstring_view root) {
    const std::wstring base(root);
    const std::wstring classes = base + L"\\Classes\\";
    // The keys of the extensions are shared with other programs; only the own value goes.
    for_each_extension([&](const std::wstring& extension) {
        (void)RegDeleteKeyValueW(
            HKEY_CURRENT_USER, (classes + extension + L"\\OpenWithProgids").c_str(), kProgId);
    });
    delete_tree(classes + kProgId);
    delete_tree(classes + L"Applications\\" + current_executable().filename().wstring());
    delete_tree(base + L"\\KoyukiPlay\\Capabilities");
    (void)RegDeleteKeyW(HKEY_CURRENT_USER, (base + L"\\KoyukiPlay").c_str());
    (void)RegDeleteKeyValueW(
        HKEY_CURRENT_USER, (base + L"\\RegisteredApplications").c_str(), kAppName);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return core::Result<void>::ok();
}

std::filesystem::path current_executable() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    path.resize(length < path.size() ? length : 0);
    return path;
}

#else

core::Result<void> register_file_types(const std::filesystem::path& /*executable*/,
                                       std::wstring_view /*root*/) {
    return core::Error{core::ErrorCode::Unsupported, "only needed on Windows"};
}

core::Result<void> unregister_file_types(std::wstring_view /*root*/) {
    return core::Error{core::ErrorCode::Unsupported, "only needed on Windows"};
}

std::filesystem::path current_executable() {
    std::error_code ignored;
    return std::filesystem::read_symlink("/proc/self/exe", ignored);
}

#endif

} // namespace koyuki::app
