#include "spot/services/llm_provider.h"

#include <string>
#include <utility>

#include "spot/services/llm_provider_catalog.h"
#include "spot/services/openai_provider.h"

namespace spot::services {

ConfigurableLlmProvider::ConfigurableLlmProvider(LlmProviderOptions options, std::shared_ptr<platform::HttpClient> http,
                                                 std::shared_ptr<platform::CredentialStore> credentials)
    : options_(std::move(options)), transport_(std::move(http), std::move(credentials),
                                               LlmTransportOptions{.timeout = options_.timeout,
                                                                   .max_retries = options_.max_retries,
                                                                   .retry_backoff = options_.retry_backoff}) {}

std::uint32_t ConfigurableLlmProvider::Capabilities() const noexcept {
    /* 只有 OpenAI 兼容格式实现了 Embedding，其余格式不声明该能力。 */
    if (options_.format != LlmFormat::OpenAi) {
        return options_.capabilities & ~ToMask(AiCapability::Embedding);
    }
    return options_.capabilities;
}

AiChatResult ConfigurableLlmProvider::Chat(const AiChatRequest& request, const interop::CancelSource& cancel) {
    AiChatResult result;
    if (!Supports(AiCapability::Chat)) {
        result.status = SPOT_ERR_UNSUPPORTED;
        return result;
    }
    if (request.messages.empty() || options_.format == LlmFormat::Unknown) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        return result;
    }

    AiChatRequest effective = request;
    if (effective.model.empty()) {
        effective.model = options_.model;
    }
    if (effective.model.empty()) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        return result;
    }
    effective.timeout = transport_.EffectiveTimeout(request.timeout);

    const std::string url = LlmChatEndpoint(options_.format, options_.base_url, effective.model);
    const std::string body = BuildLlmChatBody(options_.format, effective);
    if (url.empty() || body.empty()) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        return result;
    }

    std::string response_body;
    const spot_status status =
        transport_.Post(url, body, options_.credential_target, LlmAuthHeaderFor(options_.format),
                        LlmExtraHeaders(options_.format), effective.timeout, cancel, response_body);
    if (status != SPOT_OK) {
        result.status = status;
        return result;
    }

    AiChatResult parsed;
    const spot_status parsed_status = ParseLlmChatResponse(options_.format, response_body, parsed);
    if (parsed_status != SPOT_OK) {
        result.status = parsed_status;
        return result;
    }
    return parsed;
}

AiEmbeddingResult ConfigurableLlmProvider::Embed(const AiEmbeddingRequest& request,
                                                 const interop::CancelSource& cancel) {
    AiEmbeddingResult result;
    if (!Supports(AiCapability::Embedding)) {
        result.status = SPOT_ERR_UNSUPPORTED;
        return result;
    }
    if (request.inputs.empty() || options_.format != LlmFormat::OpenAi) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        return result;
    }

    AiEmbeddingRequest effective = request;
    if (effective.model.empty()) {
        effective.model = options_.model;
    }
    if (effective.model.empty()) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        return result;
    }
    effective.timeout = transport_.EffectiveTimeout(request.timeout);

    const std::string body = BuildEmbeddingRequestBody(effective);
    if (body.empty()) {
        result.status = SPOT_ERR_INVALID_ARGUMENT;
        return result;
    }

    std::string response_body;
    const spot_status status =
        transport_.Post(JoinLlmUrl(options_.base_url, "embeddings"), body, options_.credential_target,
                        LlmAuthHeaderFor(options_.format), {}, effective.timeout, cancel, response_body);
    if (status != SPOT_OK) {
        result.status = status;
        return result;
    }

    AiEmbeddingResult parsed;
    const spot_status parsed_status = ParseEmbeddingResponse(response_body, parsed);
    if (parsed_status != SPOT_OK) {
        result.status = parsed_status;
        return result;
    }
    return parsed;
}

bool MakeLlmProviderOptions(const spot_llm_provider& entry, LlmProviderOptions& out) {
    const LlmFormat format = ParseLlmFormat(entry.format);
    if (format == LlmFormat::Unknown || entry.base_url[0] == '\0') {
        return false;
    }

    LlmProviderOptions options;
    options.id = entry.id;
    options.format = format;
    options.base_url = entry.base_url;
    options.model = entry.model;
    options.credential_target =
        entry.credential_target[0] != '\0' ? entry.credential_target : LlmCredentialTarget(entry.id);

    const LlmProviderPreset* preset = FindLlmPreset(entry.id);
    if (preset != nullptr) {
        options.capabilities = preset->capabilities;
    } else if (format == LlmFormat::OpenAi) {
        /* 自定义 OpenAI 兼容端点可同时提供 /chat/completions 与 /embeddings。 */
        options.capabilities = ToMask(AiCapability::Chat) | ToMask(AiCapability::Embedding);
    } else {
        options.capabilities = ToMask(AiCapability::Chat);
    }
    /* 本地端点不需要凭据，避免强制读取凭据管理器。 */
    if (format == LlmFormat::Ollama || (preset != nullptr && !preset->requires_credential)) {
        options.credential_target.clear();
    }

    out = std::move(options);
    return true;
}

} // namespace spot::services
