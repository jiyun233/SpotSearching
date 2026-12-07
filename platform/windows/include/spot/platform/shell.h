#ifndef SPOT_PLATFORM_SHELL_H
#define SPOT_PLATFORM_SHELL_H

#include <filesystem>

namespace spot::platform {

/* 用 ShellExecuteW 打开路径/URL/命令行；成功返回 true。 */
bool OpenWithShell(const std::filesystem::path& target);

} // namespace spot::platform

#endif // SPOT_PLATFORM_SHELL_H
