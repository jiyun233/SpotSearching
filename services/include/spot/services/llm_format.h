#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "spot/common/status.h"
#include "spot/services/ai_provider.h"
#include "spot/services/llm_transport.h"

/*
 * 外部 LLM 的请求格式适配层。
 *
 * 一个 AiChatRequest 在不同服务上落成不同的 URL、请求体与响应结构：
 *   OpenAi    POST {base}/chat/completions          Authorization: Bearer
 *   Anthropic POST {base}/messages                   x-api-key + anthropic-version
 *   Gemini    POST {base}/models/{model}:generateContent   x-goog-api-key
 *   Ollama    POST {base}/api/chat                   无鉴权
 *
 * 纯函数：请求构造与响应解析可脱离网络单独测试。
 */
namespace spot::services {

enum class LlmFormat {
    Unknown = 0,
    OpenAi,
    Anthropic,
    Gemini,
    Ollama,
};

/* 未知文本返回 LlmFormat::Unknown，调用方据此拒绝配置。 */
LlmFormat ParseLlmFormat(std::string_view text) noexcept;
std::string_view LlmFormatName(LlmFormat format) noexcept;

/* base_url 为空时返回空串，调用方应拒绝请求。 */
std::string LlmChatEndpoint(LlmFormat format, std::string_view base_url, std::string_view model);

/* header 为空表示该格式不携带凭据。 */
LlmAuthHeader LlmAuthHeaderFor(LlmFormat format);

/* 格式要求的固定头（与凭据无关）。 */
std::vector<std::pair<std::string, std::string>> LlmExtraHeaders(LlmFormat format);

/* 格式不支持时返回空串。 */
std::string BuildLlmChatBody(LlmFormat format, const AiChatRequest& request);

/* 响应不是该格式的合法结构时返回 SPOT_ERR_PARSE。 */
spot_status ParseLlmChatResponse(LlmFormat format, std::string_view json, AiChatResult& out);

} // namespace spot::services
