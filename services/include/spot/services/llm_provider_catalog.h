#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "spot/services/ai_provider.h"
#include "spot/services/llm_format.h"

/*
 * 内置提供商预设：只描述端点、默认模型、请求格式与鉴权方式，不含任何密钥。
 * 用户可在设置页基于预设创建配置，或完全自定义 base_url 与格式。
 */
namespace spot::services {

struct LlmProviderPreset {
    std::string id;
    std::string display_name;
    LlmFormat format = LlmFormat::OpenAi;
    std::string base_url;
    std::string default_model;
    bool requires_credential = true;
    std::uint32_t capabilities = ToMask(AiCapability::Chat);
};

const std::vector<LlmProviderPreset>& BuiltinLlmPresets();
const LlmProviderPreset* FindLlmPreset(std::string_view id);

/* 凭据管理器中的目标名，强制 SpotSearching/ 前缀（见 boundaries.md 第 7 节）。 */
std::string LlmCredentialTarget(std::string_view provider_id);

} // namespace spot::services
