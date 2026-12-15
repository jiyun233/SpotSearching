#include "spot/plugin/plugin_api.h"

#include <stdio.h>
#include <string.h>

/*
 * 最小示例搜索源插件：
 *   - 只包含 C 标准库与公开 SDK 头文件，不依赖宿主内部实现；
 *   - 声明并只使用 SearchSource 能力，通过 host_api.emit_result 上报结果；
 *   - 构建后复制到 %LOCALAPPDATA%\SpotSearching\plugins 即可在设置页启用。
 */

static const spot_plugin_host_api* g_host = NULL;

static int hello_get_metadata(spot_plugin_metadata* out) {
    if (out == NULL) {
        return 1;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->abi_version = SPOT_PLUGIN_ABI_VERSION;
    snprintf(out->id, sizeof(out->id), "%s", "hello-source");
    snprintf(out->name, sizeof(out->name), "%s", "Hello Source");
    snprintf(out->version, sizeof(out->version), "%s", "1.0.0");
    out->capabilities = SPOT_PLUGIN_CAP_SEARCH_SOURCE;
    return 0;
}

static int hello_initialize(const spot_plugin_host_api* host) {
    if (host == NULL || host->struct_size < sizeof(spot_plugin_host_api) ||
        host->abi_version != SPOT_PLUGIN_ABI_VERSION || host->emit_result == NULL) {
        return 1;
    }
    g_host = host;
    if (host->log != NULL) {
        host->log(host->context, SPOT_PLUGIN_LOG_INFO, "hello-source initialized");
    }
    return 0;
}

static void hello_shutdown(void) {
    if (g_host != NULL && g_host->log != NULL) {
        g_host->log(g_host->context, SPOT_PLUGIN_LOG_INFO, "hello-source shutdown");
    }
    g_host = NULL;
}

static int hello_search(const char* query_utf8, uint32_t max_results, const spot_plugin_host_api* host) {
    char title[160];
    char subtitle[128];

    if (host == NULL || max_results == 0 || host->emit_result == NULL) {
        return 0;
    }
    if ((host->granted_capabilities & SPOT_PLUGIN_CAP_SEARCH_SOURCE) == 0) {
        return 2;
    }
    snprintf(title, sizeof(title), "Hello: %s", query_utf8 != NULL ? query_utf8 : "");
    snprintf(subtitle, sizeof(subtitle), "%s", "hello-source example plugin");

    spot_plugin_search_result result;
    result.title = title;
    result.subtitle = subtitle;
    result.target = "https://example.com/";
    result.score = 650;
    result.kind = SPOT_PLUGIN_KIND_WEB;
    host->emit_result(host->context, &result);
    return 0;
}

static const spot_plugin_export g_export = {
    .struct_size = (uint32_t)sizeof(spot_plugin_export),
    .abi_version = SPOT_PLUGIN_ABI_VERSION,
    .get_metadata = hello_get_metadata,
    .initialize = hello_initialize,
    .shutdown = hello_shutdown,
    .search = hello_search,
};

SPOT_PLUGIN_API const spot_plugin_export* spot_plugin_entry(uint32_t host_abi_version) {
    if (host_abi_version != SPOT_PLUGIN_ABI_VERSION) {
        return NULL;
    }
    return &g_export;
}
