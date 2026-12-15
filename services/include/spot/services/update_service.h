#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"
#include "spot/platform/http_client.h"

/*
 * F28 自动更新：
 *   - 清单是 HTTPS 上的一个小 JSON，包含最新版本、安装包地址与 SHA-256；
 *   - 下载后校验哈希；清单要求签名时再用 Authenticode 校验发布者；
 *   - 所有方法都是同步阻塞的，必须在后台线程调用，UI 线程只读结果。
 */
namespace spot::services {

struct UpdateRelease {
    std::string version;
    std::string channel = "stable";
    std::string installer_url;
    std::string sha256;
    std::string notes_url;
    std::string min_version;
    bool signature_required = false;
};

struct UpdateCheckResult {
    spot_status status = SPOT_ERR_INTERNAL;
    bool available = false;
    UpdateRelease release;
    std::string error;
};

struct UpdateDownloadResult {
    spot_status status = SPOT_ERR_INTERNAL;
    std::filesystem::path path;
    std::string error;
};

struct CachedInstaller {
    std::string version;
    std::filesystem::path path;
};

class UpdateService {
  public:
    UpdateService(std::shared_ptr<spot::platform::HttpClient> http, std::filesystem::path update_dir,
                  std::string current_version);

    const std::string& current_version() const noexcept {
        return current_version_;
    }

    /* channel 为空表示接受清单里的任意通道；manifest_url 为空返回 INVALID_ARGUMENT。 */
    UpdateCheckResult CheckForUpdate(std::string_view manifest_url, std::string_view channel,
                                     const spot::interop::CancelSource* cancel = nullptr) const;

    /* 下载到 update_dir/cache；已存在且哈希一致时直接复用。 */
    UpdateDownloadResult Download(const UpdateRelease& release, const spot::interop::CancelSource* cancel = nullptr);

    /* 以静默方式启动安装器并立即返回；调用方随后应退出应用，安装器会在成功后重新拉起。 */
    bool LaunchInstaller(const std::filesystem::path& installer, std::string* error = nullptr) const;

    /* 可回滚的本地安装包（低于当前版本），按版本降序。 */
    std::vector<CachedInstaller> CachedInstallers() const;

    /* 带可选前导 v 的数字版本比较；任一版本非法时返回 0。 */
    static int CompareVersions(std::string_view left, std::string_view right);
    static bool ParseVersion(std::string_view text, std::vector<int>* parts, std::string* prerelease = nullptr);
    static bool ParseManifest(std::string_view json, UpdateRelease* release, std::string* error = nullptr);

  private:
    std::shared_ptr<spot::platform::HttpClient> http_;
    std::filesystem::path update_dir_;
    std::string current_version_;
};

} // namespace spot::services
