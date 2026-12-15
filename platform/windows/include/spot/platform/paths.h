#ifndef SPOT_PLATFORM_PATHS_H
#define SPOT_PLATFORM_PATHS_H

#include <filesystem>
#include <vector>

/*
 * 所有应用数据的根目录只在这里解析，业务模块不得自行拼接用户目录。
 * 目标：%LOCALAPPDATA%\SpotSearching\
 */
namespace spot::platform {

struct AppPaths {
    std::filesystem::path root;
    std::filesystem::path config_dir;
    std::filesystem::path data_dir;
    std::filesystem::path cache_dir;
    std::filesystem::path log_dir;
    std::filesystem::path model_dir;
    std::filesystem::path plugin_dir;
    std::filesystem::path crash_dir;
    std::filesystem::path update_dir;

    /* 失败时抛出 std::runtime_error（仅初始化阶段允许异常）。 */
    static AppPaths Resolve();

    std::filesystem::path ConfigFile() const;
    std::filesystem::path DatabaseFile() const;
    std::filesystem::path HistoryFile() const;
    std::filesystem::path QueryCacheFile() const;
    std::filesystem::path FileIndexFile() const;
    std::filesystem::path FileIndexStateFile() const;
    std::filesystem::path VectorIndexFile() const;
    std::filesystem::path DiagnosticsDir() const;
    static std::vector<std::filesystem::path> DefaultIndexDirectories();
    std::filesystem::path LogFile() const;

    /* 幂等创建全部目录；失败返回 false。 */
    bool EnsureDirectories() const;
};

} // namespace spot::platform

#endif // SPOT_PLATFORM_PATHS_H
