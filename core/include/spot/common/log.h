#ifndef SPOT_COMMON_LOG_H
#define SPOT_COMMON_LOG_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * core 只输出 UTF-8 窄字符串，并经由 sink 回调交给 C++ 层（spdlog 实现）。
 * core 内部不链接任何 C++ 日志库。
 */
typedef enum spot_log_level {
    SPOT_LOG_LEVEL_TRACE = 0,
    SPOT_LOG_LEVEL_DEBUG = 1,
    SPOT_LOG_LEVEL_INFO = 2,
    SPOT_LOG_LEVEL_WARN = 3,
    SPOT_LOG_LEVEL_ERROR = 4,
    SPOT_LOG_LEVEL_CRITICAL = 5
} spot_log_level;

typedef void (*spot_log_sink_fn)(spot_log_level level, const char *utf8_message, void *user);

/* sink 由 C++ 层在启动时安装；传 NULL 表示丢弃日志。 */
void spot_log_set_sink(spot_log_sink_fn sink, void *user);

void spot_log_write(spot_log_level level, const char *utf8_message);

/* 单条日志超过 1023 字节会被截断。 */
void spot_log_printf(spot_log_level level, const char *fmt, ...);

void spot_log_vprintf(spot_log_level level, const char *fmt, va_list args);

#define SPOT_LOG_TRACE(...) spot_log_printf(SPOT_LOG_LEVEL_TRACE, __VA_ARGS__)
#define SPOT_LOG_DEBUG(...) spot_log_printf(SPOT_LOG_LEVEL_DEBUG, __VA_ARGS__)
#define SPOT_LOG_INFO(...) spot_log_printf(SPOT_LOG_LEVEL_INFO, __VA_ARGS__)
#define SPOT_LOG_WARN(...) spot_log_printf(SPOT_LOG_LEVEL_WARN, __VA_ARGS__)
#define SPOT_LOG_ERROR(...) spot_log_printf(SPOT_LOG_LEVEL_ERROR, __VA_ARGS__)
#define SPOT_LOG_CRITICAL(...) spot_log_printf(SPOT_LOG_LEVEL_CRITICAL, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* SPOT_COMMON_LOG_H */
