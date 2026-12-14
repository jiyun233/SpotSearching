#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "spot/platform/credential_store.h"
#include "spot/platform/http_client.h"
#include "spot/services/ai_provider.h"

/*
 * OpenAI 兼容 Provider：云端端点与本地 llama.cpp sidecar 共用同一实现，
 * 区别只在 base_url 与是否携带凭据。
 *
 * HTTP 状态映射（不新增 core 错误码）：
 *   2xx                    -> SPOT_OK
 *   401 / 403 / 400 / 422  -> SPOT_ERR_INVALID_ARGUMENT（凭据或参数被拒绝）
 *   404                    -> SPOT_ERR_NOT_FOUND（模型或端点不存在）
 *   408 / 429 / 5xx        -> SPOT_ERR_IO（可重试）
 *   传输失败与超时          -> SPOT_ERR_IO；取消 -> SPOT_ERR_CANCELLED
 *   响应不是合法 JSON       -> SPOT_ERR_PARSE
 */
namespace spot::services {

struct OpenAiProviderOptions {
    std::string id = "openai-compatible";
    std::string base_url = "https://api.openai.com/v1";
    std::string model;
    std::string credential_target; /* 空 = 不带 Authorization（本地 sidecar） */
    std::uint32_t capabilities = ToMask(AiCapability::Chat) | ToMask(AiCapability::Embedding);
    std::chrono::milliseconds timeout{30000};
    std::uint32_t max_retries = 2; /* 仅对可重试失败生效 */
    std::chrono::milliseconds retry_backoff{400};
};

class OpenAiCompatibleProvider final : public AiProvider {
  public:
    OpenAiCompatibleProvider(OpenAiProviderOptions options, std::shared_ptr<platform::HttpClient> http,
                             std::shared_ptr<platform::CredentialStore> credentials);

    std::string_view Id() const noexcept override {
        return options_.id;
    }

    std::uint32_t Capabilities() const noexcept override {
        return options_.capabilities;
    }

    AiChatResult Chat(const AiChatRequest& request, const interop::CancelSource& cancel) override;
    AiEmbeddingResult Embed(const AiEmbeddingRequest& request, const interop::CancelSource& cancel) override;

  private:
    spot_status Send(const std::string& path, const std::string& body, std::chrono::milliseconds timeout,
                     const interop::CancelSource& cancel, std::string& response_body);

    /* 请求超时优先，但不得超过 Provider 配置的上限；请求未指定时用配置值。 */
    std::chrono::milliseconds EffectiveTimeout(std::chrono::milliseconds requested) const noexcept;

    OpenAiProviderOptions options_;
    std::shared_ptr<platform::HttpClient> http_;
    std::shared_ptr<platform::CredentialStore> credentials_;
};

/* 纯函数：请求体构造与响应解析，测试直接覆盖，不需要网络。 */
std::string BuildChatRequestBody(const AiChatRequest& request);
std::string BuildEmbeddingRequestBody(const AiEmbeddingRequest& request);
spot_status ParseChatResponse(std::string_view json, AiChatResult& out);
spot_status ParseEmbeddingResponse(std::string_view json, AiEmbeddingResult& out);

} // namespace spot::services
