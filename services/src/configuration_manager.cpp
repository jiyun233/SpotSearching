#include "spot/services/configuration_manager.h"

#include <system_error>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::services {
namespace {

std::string ToUtf8Path(const std::filesystem::path &path)
{
    return platform::ToUtf8(path.native());
}

} // namespace

ConfigurationManager::ConfigurationManager(std::filesystem::path config_file)
    : path_(std::move(config_file))
{
}

spot_status ConfigurationManager::Load()
{
    const std::string utf8_path = ToUtf8Path(path_);
    const spot_status status = config_.load(utf8_path);

    switch (status) {
    case SPOT_OK:
        SPOT_LOG_INFO("configuration loaded from %s", utf8_path.c_str());
        return SPOT_OK;
    case SPOT_ERR_NOT_FOUND:
        SPOT_LOG_INFO("configuration missing, writing defaults to %s", utf8_path.c_str());
        return Save();
    default:
        SPOT_LOG_WARN("configuration parse failed (%s), keeping defaults", spot_status_name(status));
        return status;
    }
}

spot_status ConfigurationManager::Save() const
{
    std::error_code error;
    if (!path_.parent_path().empty()) {
        std::filesystem::create_directories(path_.parent_path(), error);
        if (error) {
            SPOT_LOG_ERROR("cannot create configuration directory: %s", error.message().c_str());
            return SPOT_ERR_IO;
        }
    }

    const spot_status status = config_.save(ToUtf8Path(path_));
    if (!spot_status_ok(status)) {
        SPOT_LOG_ERROR("configuration save failed (%s)", spot_status_name(status));
    }
    return status;
}

} // namespace spot::services
