#include "spot/common/log.h"

#include <stdio.h>

/*
 * sink 必须在启动阶段、任何 worker 线程创建之前安装；
 * 运行期不支持热替换 sink（避免引入原子依赖）。
 */
static spot_log_sink_fn g_sink = NULL;
static void *g_sink_user = NULL;

void spot_log_set_sink(spot_log_sink_fn sink, void *user)
{
    g_sink = sink;
    g_sink_user = user;
}

void spot_log_write(spot_log_level level, const char *utf8_message)
{
    spot_log_sink_fn sink = g_sink;

    if (sink == NULL || utf8_message == NULL) {
        return;
    }
    sink(level, utf8_message, g_sink_user);
}

void spot_log_vprintf(spot_log_level level, const char *fmt, va_list args)
{
    char buffer[1024];
    int written;

    if (fmt == NULL) {
        return;
    }
    written = vsnprintf(buffer, sizeof(buffer), fmt, args);
    if (written < 0) {
        return;
    }
    buffer[sizeof(buffer) - 1] = '\0';
    spot_log_write(level, buffer);
}

void spot_log_printf(spot_log_level level, const char *fmt, ...)
{
    va_list args;

    va_start(args, fmt);
    spot_log_vprintf(level, fmt, args);
    va_end(args);
}
