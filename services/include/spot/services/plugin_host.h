#ifndef SPOT_SERVICES_PLUGIN_HOST_H
#define SPOT_SERVICES_PLUGIN_HOST_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"
#include "spot/services/search_coordinator.h"

/*
 * 插件系统只暴露 C ABI（见 plugins/sdk/include/spot/plugin/plugin_api.h），
 * 不向插件传递 C++ 对象或 STL 容器；宿主与插件必须校验 ABI 版本，不一致时
 * 拒绝加载而不是尝试兼容。
 *
 * 隔离方案（F27）：独立进程托管，每个插件 DLL 由一个 spot_plugin_worker.exe 子进程
 * 加载并执行，宿主与工作进程之间只通过匿名管道上的私有帧协议通信。
 *   - DLL 仅在工作进程中从插件目录受控加载（LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
 *     LOAD_LIBRARY_SEARCH_DEFAULT_DIRS）；
 *   - 插件崩溃（访问冲突、非法指令、ExitProcess 等）只会终止该插件的工作进程，
 *     宿主检测到管道关闭/进程退出后隔离并禁用该插件，其他插件与本地搜索不受影响；
 *   - 插件只能经 host_api 上报结果（按授予的能力位与单次调用上限校验），不接触数据库与内部结构。
 *   - 工作进程查找顺序：环境变量 SPOT_PLUGIN_WORKER > 主程序同目录 > PATH。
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

    /* 枚举目录并加载元数据；目录缺失或为空返回 SPOT_OK 且不加载任何库。 */
    virtual spot_status Scan(std::string_view directory) = 0;
    virtual spot_status Enable(std::string_view plugin_id) = 0;
    virtual spot_status Disable(std::string_view plugin_id) = 0;

    /* 已发现插件的元数据；不返回任何可执行句柄。 */
    virtual std::vector<PluginDescriptor> Discovered() const = 0;

    virtual bool IsEnabled(std::string_view plugin_id) const = 0;
    virtual bool HasEnabledPlugins() const = 0;

    /* 在已启用插件上执行搜索；单插件崩溃会被隔离并禁用，不影响其他插件。 */
    virtual spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                               std::vector<SearchItem>& out) = 0;
};

/* 创建默认的独立进程插件宿主；不执行任何 I/O 或加载，直到 Scan 被调用。 */
std::unique_ptr<PluginHost> CreatePluginHost();

/* L3 深度搜索源：把 PluginHost::Search 接入 SearchCoordinator。 */
class PluginSearchSource final : public DeepSearchSource {
  public:
    explicit PluginSearchSource(PluginHost& host) : host_(host) {}

    std::string_view Name() const noexcept override {
        return "plugins";
    }

    spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                       std::vector<SearchItem>& out) override {
        return host_.Search(query, limit, cancel, out);
    }

  private:
    PluginHost& host_;
};

} // namespace spot::services

#endif // SPOT_SERVICES_PLUGIN_HOST_H
