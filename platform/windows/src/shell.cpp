#include "spot/platform/shell.h"

#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#include <shlobj.h>
#include <propkey.h>
#include <wrl/client.h>

#include <array>
#include <memory>
#include <utility>

#include "spot/platform/utf.h"

namespace spot::platform {
namespace {
using Microsoft::WRL::ComPtr;
using TaskString = std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)>;

bool IsPackagedAppId(std::wstring_view id) {
    const auto separator = id.find(L'!');
    if (separator == std::wstring_view::npos || separator == 0 || separator + 1 == id.size() ||
        id.find_first_of(L"\\/!", separator + 1) != std::wstring_view::npos) {
        return false;
    }
    const std::wstring family{id.substr(0, separator)};
    std::array<wchar_t, PACKAGE_NAME_MAX_LENGTH + 1> name{};
    std::array<wchar_t, PACKAGE_PUBLISHERID_MAX_LENGTH + 1> publisher{};
    UINT32 name_size = static_cast<UINT32>(name.size());
    UINT32 publisher_size = static_cast<UINT32>(publisher.size());
    return PackageNameAndPublisherIdFromFamilyName(family.c_str(), &name_size, name.data(), &publisher_size,
                                                   publisher.data()) == ERROR_SUCCESS;
}

} // namespace

namespace {
constexpr auto kRunKey = LR"(Software\Microsoft\Windows\CurrentVersion\Run)";
constexpr auto kRunValue = L"SpotSearching";
} // namespace

spot_status ReadStartupRegistration(bool& enabled) {
    DWORD size = 0;
    const auto result = RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, &size);
    enabled = result == ERROR_SUCCESS;
    return enabled || result == ERROR_FILE_NOT_FOUND ? SPOT_OK : SPOT_ERR_IO;
}

spot_status SetStartupRegistration(bool enabled) {
    if (!enabled) {
        const auto result = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
        return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND ? SPOT_OK : SPOT_ERR_IO;
    }
    std::array<wchar_t, 260> path{};
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) {
        return SPOT_ERR_IO;
    }
    if (length >= path.size()) {
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }
    const std::wstring command = L"\"" + std::wstring{path.data(), length} + L"\" " + std::wstring{kStartupArgument};
    if (command.size() >= path.size()) {
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        return SPOT_ERR_IO;
    }
    const auto bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    const auto result =
        RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()), bytes);
    RegCloseKey(key);
    return result == ERROR_SUCCESS ? SPOT_OK : SPOT_ERR_IO;
}

bool ReadPackagedApps(std::vector<ShellApp>& apps) {
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> entries;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&entries)))) {
        return false;
    }
    std::vector<ShellApp> found;
    HRESULT status = S_OK;
    for (ComPtr<IShellItem> item; (status = entries->Next(1, item.ReleaseAndGetAddressOf(), nullptr)) == S_OK;) {
        ComPtr<IShellItem2> properties;
        PWSTR id = nullptr;
        if (FAILED(item.As(&properties)) || FAILED(properties->GetString(PKEY_AppUserModel_ID, &id))) {
            continue;
        }
        const TaskString owned_id{id, CoTaskMemFree};
        if (id == nullptr || !IsPackagedAppId(id)) {
            continue;
        }
        PWSTR title = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &title)) && title != nullptr) {
            const TaskString owned_title{title, CoTaskMemFree};
            if (*title != L'\0') {
                found.push_back({id, title});
            }
        }
    }
    if (FAILED(status)) {
        return false;
    }
    apps = std::move(found);
    return true;
}

ShortcutIdentity ReadShortcutIdentity(const std::filesystem::path& path) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(link.As(&persist)) || FAILED(persist->Load(path.c_str(), STGM_READ))) {
        return {};
    }
    ShortcutIdentity identity;
    ComPtr<IPropertyStore> properties;
    PROPVARIANT id{};
    if (SUCCEEDED(link.As(&properties)) && SUCCEEDED(properties->GetValue(PKEY_AppUserModel_ID, &id)) &&
        id.vt == VT_LPWSTR && id.pwszVal != nullptr && IsPackagedAppId(id.pwszVal)) {
        identity.app_id = id.pwszVal;
    }
    PropVariantClear(&id);

    // A shortcut with its own arguments or working directory is a separate launch action.
    std::array<wchar_t, 32768> text{};
    if (SUCCEEDED(link->GetArguments(text.data(), static_cast<int>(text.size()))) && text.front() == L'\0' &&
        SUCCEEDED(link->GetPath(text.data(), static_cast<int>(text.size()), nullptr, 0)) && text.front() != L'\0') {
        const std::filesystem::path executable{text.data()};
        std::array<wchar_t, MAX_PATH> working_dir{};
        if (SUCCEEDED(link->GetWorkingDirectory(working_dir.data(), static_cast<int>(working_dir.size()))) &&
            (working_dir.front() == L'\0' ||
             CompareStringOrdinal(working_dir.data(), -1, executable.parent_path().c_str(), -1, TRUE) == CSTR_EQUAL)) {
            identity.executable = executable.native();
        }
    }
    return identity;
}

bool OpenWithShell(const std::filesystem::path& target) {
    if (target.empty()) {
        return false;
    }
    if (target.native().starts_with(kAppsFolderPrefix)) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(target.c_str(), nullptr, &pidl, 0, nullptr))) {
            return false;
        }
        SHELLEXECUTEINFOW execution{};
        execution.cbSize = sizeof(execution);
        execution.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI;
        execution.lpIDList = reinterpret_cast<void*>(pidl);
        execution.nShow = SW_SHOWNORMAL;
        const bool opened = ShellExecuteExW(&execution) != FALSE;
        ILFree(pidl);
        return opened;
    }
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<std::intptr_t>(result) > 32;
}

bool OpenUrl(std::string_view utf8_url) {
    if (utf8_url.empty()) {
        return false;
    }
    const auto starts_with_ci = [&](std::string_view prefix) {
        if (utf8_url.size() < prefix.size()) {
            return false;
        }
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            wchar_t left = utf8_url[i];
            wchar_t right = prefix[i];
            if (left >= L'A' && left <= L'Z') {
                left = static_cast<wchar_t>(left - L'A' + L'a');
            }
            if (left != right) {
                return false;
            }
        }
        return true;
    };
    if (!starts_with_ci("http://") && !starts_with_ci("https://")) {
        return false;
    }
    for (const char ch : utf8_url) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte <= 0x20 || byte == 0x7f) {
            return false;
        }
    }
    const std::wstring wide = FromUtf8(utf8_url);
    if (wide.empty()) {
        return false;
    }
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<std::intptr_t>(result) > 32;
}

} // namespace spot::platform
