#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "spot/config/config.h"
#include "spot/platform/credential_store.h"
#include "spot/platform/http_client.h"
#include "spot/services/ai_provider.h"
#include "spot/services/llm_format.h"
#include "spot/services/llm_transport.h"

/*
 * 可配置的多格式 LLM Provider：云端服务与本地 Ollama 共用同一实现，
 * 区别只在格式、base_url、模型与是否携带凭据。
 *
 * 能力位如实声明：只有 OpenAI 兼容格式实现了 Embedding，其余格式调用 Embed
 * 会返回 SPOT_ERR_UNSUPPORTED，且 Capabilities() 不会声明该能力。
 */
namespace spot::services {

struct LlmProviderOptions {
    std::string id = "llm";
    LlmFormat format = LlmFormat::OpenAi;
    std::string base_url;
    std::string model;
    std::string credential_target; /* 空 = 不带鉴权头 */
    std::uint32_t capabilities = ToMask(AiCapability::Chat);
    std::chrono::milliseconds timeout{30000};
    std::uint32_t max_retries = 2;
    std::chrono::milliseconds retry_backoff{400};
};

class ConfigurableLlmProvider final : public AiProvider {
  public:
    ConfigurableLlmProvider(LlmProviderOptions options, std::shared_ptr<platform::HttpClient> http,
                            std::shared_ptr<platform::CredentialStore> credentials);

    std::string_view Id() const noexcept override {
        return options_.id;
    }

    std::uint32_t Capabilities() const noexcept override;

    AiChatResult Chat(const AiChatRequest& request, const interop::CancelSource& cancel) override;
    AiEmbeddingResult Embed(const AiEmbeddingRequest& request, const interop::CancelSource& cancel) override;

  private:
    LlmProviderOptions options_;
    LlmTransport transport_;
};

/*
 * 从配置条目生成 Provider 选项：未知格式或缺少 base_url 时返回 false。
 * 凭据目标为空时回退到 SpotSearching/ai/<id>。
 */
bool MakeLlmProviderOptions(const spot_llm_provider& entry, LlmProviderOptions& out);

} // namespace spot::services
