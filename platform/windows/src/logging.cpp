#include "spot/platform/logging.h"

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/spdlog.h>

#include <memory>
#include <string>
#include <system_error>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::platform {
namespace {

std::shared_ptr<spdlog::logger> g_logger;

constexpr std::size_t kMaxLogFileBytes = 5u * 1024u * 1024u;
constexpr std::size_t kMaxLogFiles = 3u;

spdlog::level::level_enum ToSpdlogLevel(spot_log_level level) {
    switch (level) {
    case SPOT_LOG_LEVEL_TRACE:
        return spdlog::level::trace;
    case SPOT_LOG_LEVEL_DEBUG:
        return spdlog::level::debug;
    case SPOT_LOG_LEVEL_INFO:
        return spdlog::level::info;
    case SPOT_LOG_LEVEL_WARN:
        return spdlog::level::warn;
    case SPOT_LOG_LEVEL_ERROR:
        return spdlog::level::err;
    case SPOT_LOG_LEVEL_CRITICAL:
        return spdlog::level::critical;
    default:
        return spdlog::level::info;
    }
}

/* core 的日志回调。必须做映射而不是直接透传字符串等级。 */
void CoreLogSink(spot_log_level level, const char* utf8_message, void* user) {
    (void)user;
    if (!g_logger || utf8_message == nullptr) {
        return;
    }
    g_logger->log(ToSpdlogLevel(level), "{}", utf8_message);
}

} // namespace

void InitLogging(const std::filesystem::path& log_file, int core_log_level) {
    std::error_code error;
    if (!log_file.parent_path().empty()) {
        std::filesystem::create_directories(log_file.parent_path(), error);
    }

    const std::string utf8_path = ToUtf8(log_file.native());
    try {
        g_logger = spdlog::rotating_logger_mt("spotsearching", utf8_path, kMaxLogFileBytes, kMaxLogFiles);
    } catch (const spdlog::spdlog_ex&) {
        /* 日志目录不可写时降级为静默：不能因为日志失败阻止应用启动。 */
        g_logger.reset();
        return;
    }

    g_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] [t:%t] %v");
    g_logger->set_level(ToSpdlogLevel(static_cast<spot_log_level>(core_log_level)));
    /* 启动阶段的诊断信息需要立刻落盘：进程被强杀时缓冲区内容会丢失。 */
    g_logger->flush_on(spdlog::level::info);
    spdlog::set_default_logger(g_logger);

    spot_log_set_sink(&CoreLogSink, nullptr);
}

void SetLogLevel(int core_log_level) {
    if (!g_logger) {
        return;
    }
    g_logger->set_level(ToSpdlogLevel(static_cast<spot_log_level>(core_log_level)));
}

void ShutdownLogging() {
    spot_log_set_sink(nullptr, nullptr);
    spdlog::drop("spotsearching");
    g_logger.reset();
}

} // namespace spot::platform
