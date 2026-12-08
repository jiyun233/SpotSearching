#ifndef SPOT_SERVICES_APP_DISCOVERY_H
#define SPOT_SERVICES_APP_DISCOVERY_H

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace spot::services {

struct DiscoveredApp {
    std::string title;
    std::string target;
    std::string keywords;

    bool operator==(const DiscoveredApp&) const = default;
};

struct AppDiscoveryOptions {
    /* 为空时使用系统的用户 + 公共开始菜单目录；测试可注入临时目录。 */
    std::vector<std::filesystem::path> start_menu_roots;
    bool scan_app_paths = true;
    bool scan_packaged_apps = true;
};

/* Runs on a background thread. complete is false if a Shell catalog could not be read. */
std::vector<DiscoveredApp> DiscoverInstalledApps(const AppDiscoveryOptions& options = {}, bool* complete = nullptr);

using AppCatalogHandler = std::function<void(std::vector<DiscoveredApp>, bool complete)>;
void WatchInstalledApps(std::stop_token stop, const AppCatalogHandler& handle_catalog);
std::uint64_t StableAppId(std::string_view utf8_target);

} // namespace spot::services

#endif // SPOT_SERVICES_APP_DISCOVERY_H
