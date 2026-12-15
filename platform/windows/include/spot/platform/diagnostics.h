#pragma once

#include <filesystem>
#include <string_view>

#include "spot/common/status.h"
#include "spot/platform/paths.h"

/*
 * F28 诊断：
 *   - InstallCrashHandler 在进程入口尽早调用，未处理异常与 std::terminate 会写
 *     minidump 与文本摘要到 paths.crash_dir；
 *   - CreateDiagnosticsBundle 收集日志、崩溃转储、配置与系统信息，优先打成 zip。
 * 二者都不依赖 UI，失败不会阻止应用继续运行。
 */
namespace spot::platform {

void InstallCrashHandler(const AppPaths& paths, std::string_view version);

struct DiagnosticsBundle {
    spot_status status = SPOT_ERR_INTERNAL;
    std::filesystem::path path; /* 成功时为 zip 或（打包失败时）文件夹 */
};

DiagnosticsBundle CreateDiagnosticsBundle(const AppPaths& paths, std::string_view version);

} // namespace spot::platform
