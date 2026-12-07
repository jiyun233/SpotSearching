#ifndef SPOT_SERVICES_APP_DISCOVERY_H
#define SPOT_SERVICES_APP_DISCOVERY_H

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

/*
 * 应用发现（P3）：枚举开始菜单快捷方式与注册表 App Paths，产出可灌入 L1 索引的条目。
 *
 * 只做「发现」，不做索引与持久化；扫描应在后台线程执行（启动路径不允许同步扫盘）。
 * 所有字符串均为 UTF-8，标题已去掉扩展名。
 */
namespace spot::services {

struct DiscoveredApp {
    std::string title;
    std::string target;
    std::string keywords; /* 小写别名，空格分隔；当前留空 */
};

struct AppDiscoveryOptions {
    /* 为空时使用系统的用户 + 公共开始菜单目录；测试可注入临时目录。 */
    std::vector<std::filesystem::path> start_menu_roots;
    bool scan_app_paths = true;
};

/* 结果按目标去重（不区分大小写）、按标题排序。 */
std::vector<DiscoveredApp> DiscoverInstalledApps(const AppDiscoveryOptions& options = {});

/* 目标路径 → 稳定 id（FNV-1a 64），保证同一程序多次发现得到同一 id。 */
std::uint64_t StableAppId(std::string_view utf8_target);

} // namespace spot::services

#endif // SPOT_SERVICES_APP_DISCOVERY_H
