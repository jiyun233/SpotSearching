#include "spot/platform/paths.h"

#include <windows.h>
#include <shlobj.h>

#include <stdexcept>
#include <system_error>

namespace spot::platform {
namespace {

std::filesystem::path LocalAppDataDirectory() {
    PWSTR raw_path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &raw_path))) {
        throw std::runtime_error("SHGetKnownFolderPath(FOLDERID_LocalAppData) failed");
    }
    std::filesystem::path result(raw_path);
    CoTaskMemFree(raw_path);
    return result;
}

} // namespace

AppPaths AppPaths::Resolve() {
    AppPaths paths;
    paths.root = LocalAppDataDirectory() / L"SpotSearching";
    paths.config_dir = paths.root / L"config";
    paths.data_dir = paths.root / L"data";
    paths.cache_dir = paths.root / L"cache";
    paths.log_dir = paths.root / L"logs";
    paths.model_dir = paths.root / L"models";
    paths.plugin_dir = paths.root / L"plugins";
    paths.crash_dir = paths.root / L"crashes";
    paths.update_dir = paths.root / L"update";
    return paths;
}

std::filesystem::path AppPaths::ConfigFile() const {
    return config_dir / L"settings.json";
}

std::filesystem::path AppPaths::DatabaseFile() const {
    return data_dir / L"spotsearching.db";
}

std::filesystem::path AppPaths::HistoryFile() const {
    return data_dir / L"history.db";
}

std::filesystem::path AppPaths::QueryCacheFile() const {
    return cache_dir / L"l0_cache.db";
}

std::filesystem::path AppPaths::FileIndexFile() const {
    return data_dir / L"files.db";
}

std::filesystem::path AppPaths::FileIndexStateFile() const {
    return data_dir / L"files.usn";
}

std::filesystem::path AppPaths::VectorIndexFile() const {
    return data_dir / L"vectors.bin";
}

std::filesystem::path AppPaths::DiagnosticsDir() const {
    return root / L"diagnostics";
}

std::vector<std::filesystem::path> AppPaths::DefaultIndexDirectories() {
    std::vector<std::filesystem::path> directories;
    for (const auto* id :
         {&FOLDERID_Desktop, &FOLDERID_Documents, &FOLDERID_Downloads, &FOLDERID_Pictures, &FOLDERID_Videos}) {
        PWSTR raw = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &raw))) {
            directories.emplace_back(raw);
            CoTaskMemFree(raw);
        }
    }
    return directories;
}

std::filesystem::path AppPaths::LogFile() const {
    return log_dir / L"spotsearching.log";
}

bool AppPaths::EnsureDirectories() const {
    std::error_code error;
    const std::filesystem::path* directories[] = {
        &config_dir, &data_dir, &cache_dir, &log_dir, &model_dir, &plugin_dir, &crash_dir, &update_dir,
    };

    for (const std::filesystem::path* directory : directories) {
        std::filesystem::create_directories(*directory, error);
        if (error) {
            return false;
        }
    }
    return true;
}

} // namespace spot::platform
