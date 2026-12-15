#include "spot/plugin/plugin_api.h"

#include <stdio.h>
#include <string.h>

/* 测试夹具：search 触发访问冲突，验证独立工作进程崩溃被隔离、插件自动禁用。 */
static int crash_get_metadata(spot_plugin_metadata* out) {
    if (out == NULL) {
        return 1;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->abi_version = SPOT_PLUGIN_ABI_VERSION;
    snprintf(out->id, sizeof(out->id), "%s", "crash-plugin");
    snprintf(out->name, sizeof(out->name), "%s", "Crash Plugin");
    snprintf(out->version, sizeof(out->version), "%s", "1.0.0");
    out->capabilities = SPOT_PLUGIN_CAP_SEARCH_SOURCE;
    return 0;
}

static int crash_initialize(const spot_plugin_host_api* host) {
    (void)host;
    return 0;
}

static void crash_shutdown(void) {}

static int crash_search(const char* query_utf8, uint32_t max_results, const spot_plugin_host_api* host) {
    volatile int* pointer = (volatile int*)0;
    (void)query_utf8;
    (void)max_results;
    (void)host;
    *pointer = 1;
    return 0;
}

static const spot_plugin_export g_export = {
    .struct_size = (uint32_t)sizeof(spot_plugin_export),
    .abi_version = SPOT_PLUGIN_ABI_VERSION,
    .get_metadata = crash_get_metadata,
    .initialize = crash_initialize,
    .shutdown = crash_shutdown,
    .search = crash_search,
};

SPOT_PLUGIN_API const spot_plugin_export* spot_plugin_entry(uint32_t host_abi_version) {
    return host_abi_version == SPOT_PLUGIN_ABI_VERSION ? &g_export : NULL;
}
