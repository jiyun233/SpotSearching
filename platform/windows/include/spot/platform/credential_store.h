#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "spot/common/status.h"

/*
 * AI 凭据只允许存放在 Windows 凭据管理器，禁止写入 settings.json（见 boundaries.md 第 7 节）。
 * 目标名必须以 "SpotSearching/" 开头，避免与其他应用的凭据互相覆盖。
 */
namespace spot::platform {

struct Credential {
    std::string target;
    std::string user;
    std::string secret;
};

class CredentialStore {
  public:
    virtual ~CredentialStore() = default;

    /* 目标名非法或密钥超长返回 SPOT_ERR_INVALID_ARGUMENT。 */
    virtual spot_status Write(const Credential& credential) = 0;

    /* 不存在返回 SPOT_ERR_NOT_FOUND；out 保持不变。 */
    virtual spot_status Read(std::string_view target, Credential& out) = 0;

    virtual spot_status Delete(std::string_view target) = 0;
};

std::unique_ptr<CredentialStore> MakeWindowsCredentialStore();

} // namespace spot::platform
