#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"
#include "spot/platform/credential_store.h"
#include "spot/platform/http_client.h"

/*
 * LLM 出站请求的唯一通道：负责 URL 拼接、鉴权头、重试与 HTTP 状态映射。
 * OpenAI 兼容 Provider 与多格式 Provider 共用，保证超时、取消与重试语义一致。
 *
 * HTTP 状态映射（不新增 core 错误码）：
 *   2xx                    -> SPOT_OK
 *   401 / 403 / 400 / 422  -> SPOT_ERR_INVALID_ARGUMENT（凭据或参数被拒绝）
 *   404                    -> SPOT_ERR_NOT_FOUND（模型或端点不存在）
 *   408 / 429 / 5xx        -> SPOT_ERR_IO（可重试）
 *   传输失败与超时          -> SPOT_ERR_IO；取消 -> SPOT_ERR_CANCELLED
 */
namespace spot::services {

struct LlmTransportOptions {
    std::chrono::milliseconds timeout{30000};
    std::uint32_t max_retries = 2; /* 仅对可重试失败生效 */
    std::chrono::milliseconds retry_backoff{400};
};

/* 鉴权头的写法：header 为空表示该格式不需要凭据。 */
struct LlmAuthHeader {
    std::string header;
    std::string prefix;
};

std::string JoinLlmUrl(std::string_view base, std::string_view path);
spot_status MapLlmHttpStatus(int http_status) noexcept;
bool IsRetryableLlmHttp(int http_status) noexcept;
bool SleepCancelable(std::chrono::milliseconds delay, const interop::CancelSource& cancel);

class LlmTransport {
  public:
    LlmTransport(std::shared_ptr<platform::HttpClient> http, std::shared_ptr<platform::CredentialStore> credentials,
                 LlmTransportOptions options);

    /*
     * 发送 JSON 请求。credential_target 为空时不带鉴权头（本地 sidecar）。
     * 凭据读取失败直接返回对应错误码，不发出请求。
     */
    spot_status Post(std::string_view url, const std::string& body, std::string_view credential_target,
                     const LlmAuthHeader& auth, const std::vector<std::pair<std::string, std::string>>& headers,
                     std::chrono::milliseconds timeout, const interop::CancelSource& cancel,
                     std::string& response_body);

    /* 请求超时优先，但不得超过配置上限；请求未指定时用配置值。 */
    std::chrono::milliseconds EffectiveTimeout(std::chrono::milliseconds requested) const noexcept;

  private:
    std::shared_ptr<platform::HttpClient> http_;
    std::shared_ptr<platform::CredentialStore> credentials_;
    LlmTransportOptions options_;
};

} // namespace spot::services
