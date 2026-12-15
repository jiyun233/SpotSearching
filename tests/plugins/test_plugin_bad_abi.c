#include "spot/plugin/plugin_api.h"

#include <stdio.h>
#include <string.h>

/* 测试夹具：导出表 ABI 版本与宿主不一致，宿主必须拒绝加载并记录日志。 */
static const spot_plugin_export g_export = {
    .struct_size = (uint32_t)sizeof(spot_plugin_export),
    .abi_version = SPOT_PLUGIN_ABI_VERSION + 1u,
};

SPOT_PLUGIN_API const spot_plugin_export* spot_plugin_entry(uint32_t host_abi_version) {
    (void)host_abi_version;
    return &g_export;
}
