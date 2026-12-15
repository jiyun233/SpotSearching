#ifndef SPOT_PLATFORM_SHELL_H
#define SPOT_PLATFORM_SHELL_H

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"

namespace spot::platform {

inline constexpr std::wstring_view kAppsFolderPrefix = L"shell:AppsFolder\\";

inline constexpr std::wstring_view kStartupArgument = L"--startup";

spot_status ReadStartupRegistration(bool& enabled);
spot_status SetStartupRegistration(bool enabled);

struct ShellApp {
    std::wstring id;
    std::wstring title;
};

struct ShortcutIdentity {
    std::wstring app_id;
    std::wstring executable;
};

bool ReadPackagedApps(std::vector<ShellApp>& apps);
ShortcutIdentity ReadShortcutIdentity(const std::filesystem::path& path);

/* 使用 Shell 打开文件系统路径或 AppsFolder 应用。 */
bool OpenWithShell(const std::filesystem::path& target);

/* 仅允许 http/https URL；使用默认浏览器打开（ShellExecuteW）。 */
bool OpenUrl(std::string_view utf8_url);

} // namespace spot::platform

#endif // SPOT_PLATFORM_SHELL_H
