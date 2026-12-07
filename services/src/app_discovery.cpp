#include "spot/services/app_discovery.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <utility>

#include "spot/platform/utf.h"

namespace spot::services {
namespace {

bool EqualsIgnoreCase(std::wstring_view left, std::wstring_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (std::towlower(left[i]) != std::towlower(right[i])) {
            return false;
        }
    }
    return true;
}

bool EndsWithIgnoreCase(std::wstring_view text, std::wstring_view suffix) {
    if (text.size() < suffix.size()) {
        return false;
    }
    return EqualsIgnoreCase(text.substr(text.size() - suffix.size()), suffix);
}

std::string LowerAscii(std::string_view text) {
    std::string lowered{text};
    for (char& ch : lowered) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return lowered;
}

std::filesystem::path KnownFolder(REFKNOWNFOLDERID folder) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(folder, KF_FLAG_DEFAULT, nullptr, &raw))) {
        return {};
    }
    std::filesystem::path result{raw};
    CoTaskMemFree(raw);
    return result;
}

void ScanShortcuts(const std::filesystem::path& root, std::vector<DiscoveredApp>& out) {
    std::error_code error;
    if (!std::filesystem::is_directory(root, error) || error) {
        return;
    }

    std::filesystem::recursive_directory_iterator iterator(
        root, std::filesystem::directory_options::skip_permission_denied, error);
    const std::filesystem::recursive_directory_iterator end;

    while (!error && iterator != end) {
        const std::filesystem::directory_entry& entry = *iterator;
        std::error_code type_error;
        if (entry.is_regular_file(type_error) && !type_error) {
            const std::wstring extension = entry.path().extension().wstring();
            if (EqualsIgnoreCase(extension, L".lnk")) {
                DiscoveredApp app;
                app.title = spot::platform::ToUtf8(entry.path().stem().wstring());
                app.target = spot::platform::ToUtf8(entry.path().wstring());
                out.push_back(std::move(app));
            }
        }
        iterator.increment(error);
    }
}

std::wstring QueryDefaultValue(HKEY key) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, nullptr, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || type != REG_SZ ||
        bytes == 0) {
        return {};
    }

    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(key, nullptr, nullptr, nullptr, reinterpret_cast<BYTE*>(value.data()), &bytes) !=
        ERROR_SUCCESS) {
        return {};
    }
    while (!value.empty() && value.back() == L'\0') {
        value.pop_back();
    }
    return value;
}

void ScanAppPaths(HKEY hive, std::vector<DiscoveredApp>& out) {
    HKEY root = nullptr;
    if (RegOpenKeyExW(hive, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths", 0, KEY_READ | KEY_WOW64_64KEY,
                      &root) != ERROR_SUCCESS) {
        return;
    }

    for (DWORD index = 0;; ++index) {
        wchar_t name[256]{};
        DWORD name_length = static_cast<DWORD>(std::size(name));
        if (RegEnumKeyExW(root, index, name, &name_length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }

        HKEY app_key = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ | KEY_WOW64_64KEY, &app_key) != ERROR_SUCCESS) {
            continue;
        }
        std::wstring target = QueryDefaultValue(app_key);
        RegCloseKey(app_key);

        if (target.empty() || !EndsWithIgnoreCase(target, L".exe")) {
            continue;
        }
        std::error_code error;
        if (!std::filesystem::is_regular_file(std::filesystem::path{target}, error) || error) {
            continue; /* 注册表残留的死路径 */
        }

        DiscoveredApp app;
        app.title = spot::platform::ToUtf8(std::filesystem::path{target}.stem().wstring());
        app.target = spot::platform::ToUtf8(target);
        out.push_back(std::move(app));
    }

    RegCloseKey(root);
}

} // namespace

std::uint64_t StableAppId(std::string_view utf8_target) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const char ch : utf8_target) {
        hash ^= static_cast<unsigned char>(ch);
        hash *= 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

std::vector<DiscoveredApp> DiscoverInstalledApps(const AppDiscoveryOptions& options) {
    std::vector<DiscoveredApp> found;

    if (options.start_menu_roots.empty()) {
        for (const KNOWNFOLDERID* folder : {&FOLDERID_Programs, &FOLDERID_CommonPrograms}) {
            const std::filesystem::path root = KnownFolder(*folder);
            if (!root.empty()) {
                ScanShortcuts(root, found);
            }
        }
    } else {
        for (const std::filesystem::path& root : options.start_menu_roots) {
            ScanShortcuts(root, found);
        }
    }

    if (options.scan_app_paths) {
        ScanAppPaths(HKEY_CURRENT_USER, found);
        ScanAppPaths(HKEY_LOCAL_MACHINE, found);
    }

    /* 同一目标只保留第一条（开始菜单优先于 App Paths）。 */
    std::unordered_set<std::uint64_t> seen;
    std::vector<DiscoveredApp> unique;
    unique.reserve(found.size());
    for (DiscoveredApp& app : found) {
        if (!seen.insert(StableAppId(LowerAscii(app.target))).second) {
            continue;
        }
        unique.push_back(std::move(app));
    }

    std::sort(unique.begin(), unique.end(),
              [](const DiscoveredApp& left, const DiscoveredApp& right) { return left.title < right.title; });
    return unique;
}

} // namespace spot::services
