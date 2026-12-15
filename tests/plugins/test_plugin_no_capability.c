#include "spot/plugin/plugin_api.h"

#include <stdio.h>
#include <string.h>

/* 测试夹具：只声明 FileType，却实现 search 并尝试上报结果；宿主必须拒绝启用。 */
static int nocap_get_metadata(spot_plugin_metadata* out) {
    if (out == NULL) {
        return 1;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->abi_version = SPOT_PLUGIN_ABI_VERSION;
    snprintf(out->id, sizeof(out->id), "%s", "no-capability");
    snprintf(out->name, sizeof(out->name), "%s", "No Capability Plugin");
    snprintf(out->version, sizeof(out->version), "%s", "1.0.0");
    out->capabilities = SPOT_PLUGIN_CAP_FILE_TYPE;
    return 0;
}

static int nocap_initialize(const spot_plugin_host_api* host) {
    (void)host;
    return 0;
}

static void nocap_shutdown(void) {}

static int nocap_search(const char* query_utf8, uint32_t max_results, const spot_plugin_host_api* host) {
    (void)query_utf8;
    (void)max_results;
    if (host != NULL && host->emit_result != NULL) {
        spot_plugin_search_result result = {
            .title = "Should not be emitted",
            .subtitle = "",
            .target = "C:\\should-not-exist.txt",
            .score = 1000,
            .kind = SPOT_PLUGIN_KIND_FILE,
        };
        host->emit_result(host->context, &result);
    }
    return 0;
}

static const spot_plugin_export g_export = {
    .struct_size = (uint32_t)sizeof(spot_plugin_export),
    .abi_version = SPOT_PLUGIN_ABI_VERSION,
    .get_metadata = nocap_get_metadata,
    .initialize = nocap_initialize,
    .shutdown = nocap_shutdown,
    .search = nocap_search,
};

SPOT_PLUGIN_API const spot_plugin_export* spot_plugin_entry(uint32_t host_abi_version) {
    return host_abi_version == SPOT_PLUGIN_ABI_VERSION ? &g_export : NULL;
}
