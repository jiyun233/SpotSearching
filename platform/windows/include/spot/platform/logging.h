#ifndef SPOT_PLATFORM_LOGGING_H
#define SPOT_PLATFORM_LOGGING_H

#include <filesystem>

/*
 * 唯一的日志初始化点：spdlog 只出现在 platform 层实现中。
 * core 与 C++ 业务层统一使用 spot/common/log.h 里的 SPOT_LOG_* 宏，
 * 由本模块安装的 sink 转发到 spdlog，避免出现第二条日志通道。
 */
namespace spot::platform {

/* core_log_level 取值与 spot_log_level 一致（0=Trace .. 5=Critical）。 */
void InitLogging(const std::filesystem::path& log_file, int core_log_level);

/* 运行时调整日志等级（配置热生效）；未初始化时为空操作。 */
void SetLogLevel(int core_log_level);

void ShutdownLogging();

} // namespace spot::platform

#endif // SPOT_PLATFORM_LOGGING_H
