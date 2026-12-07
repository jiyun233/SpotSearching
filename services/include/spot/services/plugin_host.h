#ifndef SPOT_SERVICES_PLUGIN_HOST_H
#define SPOT_SERVICES_PLUGIN_HOST_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"

/*
 * 插件系统只暴露 C ABI，不向插件传递 C++ 对象或 STL 容器。
 * 宿主与插件必须校验 AbiVersion，不一致时拒绝加载而不是尝试兼容。
 * 权限与沙箱设计推迟到 P13，本文件只固定版本与能力模型。
 */
namespace spot::services {

inline constexpr std::uint32_t kPluginAbiVersion = 1;

enum class PluginCapability : std::uint32_t {
    None = 0,
    SearchSource = 1u << 0,
    FileType = 1u << 1,
    Command = 1u << 2,
    AiProvider = 1u << 3,
    UiExtension = 1u << 4,
};

struct PluginDescriptor {
    std::string id;
    std::string display_name;
    std::string version;
    std::uint32_t abi_version = 0;
    std::uint32_t capabilities = 0;
};

class PluginHost {
  public:
    virtual ~PluginHost() = default;

    virtual spot_status Scan(std::string_view directory) = 0;
    virtual spot_status Enable(std::string_view plugin_id) = 0;
    virtual spot_status Disable(std::string_view plugin_id) = 0;

    /* 已发现插件的元数据；不返回任何可执行句柄。 */
    virtual std::vector<PluginDescriptor> Discovered() const = 0;
};

} // namespace spot::services

#endif // SPOT_SERVICES_PLUGIN_HOST_H
