#include "spot/services/app_discovery.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "spot/platform/file_catalog.h"
#include "spot/platform/shell.h"
#include "spot/platform/utf.h"

namespace spot::services {
namespace {

constexpr wchar_t kAppPaths[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths";
constexpr DWORD kCatalogPollMs = 45'000;
constexpr DWORD kShortcutDebounceMs = 400;

class ShellApartment {
  public:
    ShellApartment() = default;
    ~ShellApartment() {
        if (SUCCEEDED(initialized_)) {
            CoUninitialize();
        }
    }
    ShellApartment(const ShellApartment&) = delete;
    ShellApartment& operator=(const ShellApartment&) = delete;

  private:
    HRESULT initialized_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
};

bool EqualsIgnoreCase(std::wstring_view left, std::wstring_view right) {
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

std::vector<std::filesystem::path> StartMenuRoots() {
    std::vector<std::filesystem::path> roots;
    for (const auto* folder : {&FOLDERID_Programs, &FOLDERID_CommonPrograms}) {
        PWSTR raw = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(*folder, KF_FLAG_DEFAULT, nullptr, &raw))) {
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned{raw, CoTaskMemFree};
            roots.emplace_back(raw);
        }
    }
    return roots;
}

std::wstring PackagedTarget(std::wstring_view id) {
    return std::wstring{platform::kAppsFolderPrefix} + std::wstring{id};
}

void ScanShortcuts(const std::filesystem::path& root, std::vector<std::filesystem::path>& shortcuts) {
    std::error_code error;
    auto iterator = std::filesystem::recursive_directory_iterator(
        root, std::filesystem::directory_options::skip_permission_denied, error);
    for (; !error && iterator != std::filesystem::recursive_directory_iterator{}; iterator.increment(error)) {
        const auto& entry = *iterator;
        std::error_code type_error;
        if (EqualsIgnoreCase(entry.path().extension().native(), L".lnk") && entry.is_regular_file(type_error)) {
            shortcuts.push_back(entry.path());
        }
    }
}

std::wstring QueryDefaultValue(HKEY key) {
    constexpr DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
    DWORD bytes = 0;
    if (RegGetValueW(key, nullptr, nullptr, flags, nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) {
        return {};
    }
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, nullptr, nullptr, flags, nullptr, value.data(), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    value.resize(std::char_traits<wchar_t>::length(value.c_str()));
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') {
        value = value.substr(1, value.size() - 2);
    }
    return value;
}

void AppendAlias(DiscoveredApp& app, std::string_view alias) {
    if (alias.empty() || alias == app.title || alias == app.keywords) {
        return;
    }
    if (!app.keywords.empty()) {
        app.keywords += ' ';
    }
    app.keywords += alias;
}

void ScanAppPaths(HKEY hive, REGSAM view, std::unordered_map<std::uint64_t, std::size_t>& executables,
                  std::vector<DiscoveredApp>& out) {
    HKEY root = nullptr;
    if (RegOpenKeyExW(hive, kAppPaths, 0, KEY_READ | view, &root) != ERROR_SUCCESS) {
        return;
    }
    const std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)> root_key{root, RegCloseKey};
    for (DWORD index = 0;; ++index) {
        wchar_t name[256]{};
        DWORD name_length = static_cast<DWORD>(std::size(name));
        if (RegEnumKeyExW(root, index, name, &name_length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        HKEY raw_app = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ | view, &raw_app) != ERROR_SUCCESS) {
            continue;
        }
        const std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)> app_key{raw_app, RegCloseKey};
        const std::filesystem::path target{QueryDefaultValue(app_key.get())};
        std::error_code error;
        if (!target.is_absolute() || !EqualsIgnoreCase(target.extension().native(), L".exe") ||
            !std::filesystem::is_regular_file(target, error)) {
            continue;
        }
        const auto utf8_target = platform::ToUtf8(target.native());
        const auto [position, added] = executables.try_emplace(StableAppId(utf8_target), out.size());
        if (added) {
            out.push_back({platform::ToUtf8(target.stem().native()), utf8_target, {}});
        } else {
            AppendAlias(out[position->second], platform::ToUtf8(target.stem().native()));
        }
        AppendAlias(out[position->second], platform::ToUtf8(std::filesystem::path{name}.stem().native()));
    }
}

} // namespace

std::uint64_t StableAppId(std::string_view utf8_target) {
    const auto target = platform::FromUtf8(utf8_target);
    if (!EqualsIgnoreCase(std::wstring_view{target}.substr(0, platform::kAppsFolderPrefix.size()),
                          platform::kAppsFolderPrefix)) {
        return platform::StablePathId(utf8_target);
    }
    const std::string normalized = platform::NormalizeSearchText(utf8_target);
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char ch : normalized) {
        hash = (hash ^ ch) * 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

std::vector<DiscoveredApp> DiscoverInstalledApps(const AppDiscoveryOptions& options, bool* complete) {
    const ShellApartment apartment;
    std::vector<DiscoveredApp> found;
    std::unordered_map<std::uint64_t, std::size_t> packaged;
    std::vector<platform::ShellApp> shell_apps;
    const bool shell_ok = !options.scan_packaged_apps || platform::ReadPackagedApps(shell_apps);
    if (complete != nullptr) {
        *complete = shell_ok;
    }
    for (const auto& app : shell_apps) {
        auto target = platform::ToUtf8(PackagedTarget(app.id));
        if (packaged.try_emplace(StableAppId(target), found.size()).second) {
            found.push_back({platform::ToUtf8(app.title), std::move(target), {}});
        }
    }

    const auto roots = options.start_menu_roots.empty() ? StartMenuRoots() : options.start_menu_roots;
    std::unordered_set<std::uint64_t> shortcuts_seen;
    std::unordered_map<std::uint64_t, std::size_t> executables;
    for (const auto& root : roots) {
        std::vector<std::filesystem::path> shortcuts;
        ScanShortcuts(root, shortcuts);
        std::sort(shortcuts.begin(), shortcuts.end());
        for (const auto& path : shortcuts) {
            auto target = platform::ToUtf8(path.native());
            if (!shortcuts_seen.insert(StableAppId(target)).second) {
                continue;
            }
            auto title = platform::ToUtf8(path.stem().native());
            const auto identity = platform::ReadShortcutIdentity(path);
            if (!identity.app_id.empty()) {
                if (const auto existing = packaged.find(StableAppId(platform::ToUtf8(PackagedTarget(identity.app_id))));
                    existing != packaged.end()) {
                    AppendAlias(found[existing->second], title);
                    continue;
                }
            }
            if (!identity.executable.empty()) {
                const auto [position, added] =
                    executables.try_emplace(StableAppId(platform::ToUtf8(identity.executable)), found.size());
                if (!added) {
                    AppendAlias(found[position->second], title);
                    continue;
                }
            }
            found.push_back({std::move(title), std::move(target), {}});
        }
    }

    if (options.scan_app_paths) {
        for (const HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            for (REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
                ScanAppPaths(hive, view, executables, found);
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& left, const auto& right) {
        return left.title == right.title ? left.target < right.target : left.title < right.title;
    });
    return found;
}

void WatchInstalledApps(std::stop_token stop, const AppCatalogHandler& handle_catalog) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    AppDiscoveryOptions options;
    options.start_menu_roots = StartMenuRoots();
    const std::unique_ptr<void, decltype(&CloseHandle)> stop_event{CreateEventW(nullptr, TRUE, FALSE, nullptr),
                                                                   CloseHandle};
    const std::stop_callback on_stop(stop, [&] {
        if (stop_event) {
            SetEvent(stop_event.get());
        }
    });
    using Watch = std::unique_ptr<void, decltype(&FindCloseChangeNotification)>;
    std::vector<Watch> watchers;
    std::vector<HANDLE> handles{stop_event.get()};
    if (stop_event) {
        for (const auto& root : options.start_menu_roots) {
            const auto watch = FindFirstChangeNotificationW(root.c_str(), TRUE,
                                                            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                                                FILE_NOTIFY_CHANGE_LAST_WRITE);
            if (watch != INVALID_HANDLE_VALUE) {
                watchers.emplace_back(watch, FindCloseChangeNotification);
                handles.push_back(watch);
            }
        }
    }
    while (!stop.stop_requested()) {
        bool complete = false;
        auto apps = DiscoverInstalledApps(options, &complete);
        if (stop.stop_requested()) {
            return;
        }
        handle_catalog(std::move(apps), complete);
        if (!stop_event) {
            return;
        }
        const auto result =
            WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, kCatalogPollMs);
        if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) {
            return;
        }
        if (result != WAIT_TIMEOUT) {
            const auto index = static_cast<std::size_t>(result - WAIT_OBJECT_0);
            if (!FindNextChangeNotification(handles[index])) {
                watchers[index - 1].reset();
                watchers.erase(watchers.begin() + static_cast<std::ptrdiff_t>(index - 1));
                handles.erase(handles.begin() + static_cast<std::ptrdiff_t>(index));
            }
            if (WaitForSingleObject(stop_event.get(), kShortcutDebounceMs) == WAIT_OBJECT_0) {
                return;
            }
        }
    }
}

} // namespace spot::services
