#ifndef SPOT_SERVICES_CONFIGURATION_MANAGER_H
#define SPOT_SERVICES_CONFIGURATION_MANAGER_H

#include <filesystem>
#include <utility>

#include "spot/core/interop.hpp"

/*
 * 配置文件（JSON）的读写入口。
 * 只做持久化与默认值填充，不做业务校验；UI 层负责把错误码翻译成文案。
 */
namespace spot::services {

class ConfigurationManager {
  public:
    explicit ConfigurationManager(std::filesystem::path config_file);

    ~ConfigurationManager() = default;

    ConfigurationManager(const ConfigurationManager&) = delete;
    ConfigurationManager& operator=(const ConfigurationManager&) = delete;

    /* 文件不存在时写入默认配置并返回 OK；解析失败时保留默认值并返回原错误码。 */
    spot_status Load();

    spot_status Save() const;

    /* 从磁盘重新读取完整配置；失败时保留当前配置不变。 */
    spot_status Reload();

    spot_config& config() noexcept {
        return *config_.get();
    }
    const spot_config& config() const noexcept {
        return *config_.get();
    }

    const std::filesystem::path& path() const noexcept {
        return path_;
    }

  private:
    /* 首次加载（或旧版配置迁移）时把内置 AI 服务商预设写入配置，返回是否发生了写入。 */
    bool SeedBuiltinProvidersIfNeeded();

    interop::Config config_;
    std::filesystem::path path_;
};

} // namespace spot::services

#endif // SPOT_SERVICES_CONFIGURATION_MANAGER_H
