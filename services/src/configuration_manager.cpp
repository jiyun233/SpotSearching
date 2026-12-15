#include "spot/services/configuration_manager.h"

#include <windows.h>

#include <atomic>
#include <system_error>

#include "spot/common/log.h"
#include "spot/platform/utf.h"
#include "spot/services/llm_provider_catalog.h"

namespace spot::services {
namespace {

std::string ToUtf8Path(const std::filesystem::path& path) {
    return platform::ToUtf8(path.native());
}

/* Keep staging and destination on the same volume for a single rename. */
std::filesystem::path ReserveConfigFile(const std::filesystem::path& destination) {
    static std::atomic<unsigned long long> next_id{0};
    const auto process = std::to_wstring(GetCurrentProcessId());
    for (;;) {
        auto path = destination;
        path += L"." + process + L"." + std::to_wstring(next_id.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
        const HANDLE file =
            CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            return path;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) {
            return {};
        }
    }
}

bool FlushConfigFile(const std::filesystem::path& path) {
    const HANDLE file =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool flushed = FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    return flushed;
}

} // namespace

ConfigurationManager::ConfigurationManager(std::filesystem::path config_file) : path_(std::move(config_file)) {}

bool ConfigurationManager::SeedBuiltinProvidersIfNeeded() {
    if (config().ai_builtin_seeded != 0) {
        return false;
    }
    const std::size_t added = AddMissingBuiltinProviders(config());
    config().ai_builtin_seeded = 1;
    SPOT_LOG_INFO("内置 AI 服务商预设已写入配置：新增 %zu 个", added);
    return true;
}

spot_status ConfigurationManager::Load() {
    const std::string utf8_path = ToUtf8Path(path_);
    const spot_status status = config_.load(utf8_path);

    switch (status) {
    case SPOT_OK:
        SPOT_LOG_INFO("configuration loaded from %s", utf8_path.c_str());
        if (SeedBuiltinProvidersIfNeeded()) {
            const spot_status saved = Save();
            if (!spot_status_ok(saved)) {
                SPOT_LOG_WARN("内置 AI 服务商预设写入配置失败（%s）", spot_status_name(saved));
            }
        }
        return SPOT_OK;
    case SPOT_ERR_NOT_FOUND:
        SPOT_LOG_INFO("configuration missing, writing defaults to %s", utf8_path.c_str());
        SeedBuiltinProvidersIfNeeded();
        return Save();
    default:
        SPOT_LOG_WARN("configuration parse failed (%s), keeping defaults", spot_status_name(status));
        SeedBuiltinProvidersIfNeeded();
        return status;
    }
}

spot_status ConfigurationManager::Reload() {
    interop::Config fresh;
    const spot_status status = fresh.load(ToUtf8Path(path_));
    if (status != SPOT_OK) {
        SPOT_LOG_WARN("configuration reload failed (%s), keeping current", spot_status_name(status));
        return status;
    }
    config_.swap(fresh);
    SPOT_LOG_INFO("configuration reloaded from %s", ToUtf8Path(path_).c_str());
    if (SeedBuiltinProvidersIfNeeded()) {
        const spot_status saved = Save();
        if (!spot_status_ok(saved)) {
            SPOT_LOG_WARN("内置 AI 服务商预设写入配置失败（%s）", spot_status_name(saved));
        }
    }
    return SPOT_OK;
}

spot_status ConfigurationManager::Save() const {
    std::error_code error;
    if (!path_.parent_path().empty()) {
        std::filesystem::create_directories(path_.parent_path(), error);
        if (error) {
            SPOT_LOG_ERROR("cannot create configuration directory: %s", error.message().c_str());
            return SPOT_ERR_IO;
        }
    }

    const auto temporary = ReserveConfigFile(path_);
    if (temporary.empty()) {
        SPOT_LOG_ERROR("cannot create a staging file for configuration");
        return SPOT_ERR_IO;
    }

    spot_status status = config_.save(ToUtf8Path(temporary));
    if (spot_status_ok(status) &&
        (!FlushConfigFile(temporary) ||
         MoveFileExW(temporary.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE)) {
        status = SPOT_ERR_IO;
    }
    if (!spot_status_ok(status)) {
        std::filesystem::remove(temporary, error);
        SPOT_LOG_ERROR("configuration save failed (%s)", spot_status_name(status));
    }
    return status;
}

} // namespace spot::services
