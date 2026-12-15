#include "spot/services/llm_provider_catalog.h"

#include <cstdio>
#include <string>
#include <vector>

namespace spot::services {
namespace {

constexpr std::uint32_t kChat = ToMask(AiCapability::Chat);
constexpr std::uint32_t kChatAndEmbedding = ToMask(AiCapability::Chat) | ToMask(AiCapability::Embedding);

std::vector<LlmProviderPreset> BuildPresets() {
    std::vector<LlmProviderPreset> presets;
    presets.push_back({.id = "openai",
                       .display_name = "OpenAI",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.openai.com/v1",
                       .default_model = "gpt-4o-mini",
                       .requires_credential = true,
                       .capabilities = kChatAndEmbedding});
    presets.push_back({.id = "anthropic",
                       .display_name = "Anthropic Claude",
                       .format = LlmFormat::Anthropic,
                       .base_url = "https://api.anthropic.com/v1",
                       .default_model = "claude-3-5-haiku-latest",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "gemini",
                       .display_name = "Google Gemini",
                       .format = LlmFormat::Gemini,
                       .base_url = "https://generativelanguage.googleapis.com/v1beta",
                       .default_model = "gemini-2.0-flash",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "deepseek",
                       .display_name = "DeepSeek",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.deepseek.com/v1",
                       .default_model = "deepseek-chat",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "qwen",
                       .display_name = "通义千问",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://dashscope.aliyuncs.com/compatible-mode/v1",
                       .default_model = "qwen-plus",
                       .requires_credential = true,
                       .capabilities = kChatAndEmbedding});
    presets.push_back({.id = "zhipu",
                       .display_name = "智谱 GLM",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://open.bigmodel.cn/api/paas/v4",
                       .default_model = "glm-4-flash",
                       .requires_credential = true,
                       .capabilities = kChatAndEmbedding});
    presets.push_back({.id = "moonshot",
                       .display_name = "Moonshot Kimi",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.moonshot.cn/v1",
                       .default_model = "moonshot-v1-8k",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "volcengine",
                       .display_name = "豆包·火山方舟",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://ark.cn-beijing.volces.com/api/v3",
                       .default_model = "doubao-seed-2-1-pro-260915",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "siliconflow",
                       .display_name = "硅基流动 SiliconFlow",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.siliconflow.cn/v1",
                       .default_model = "deepseek-ai/DeepSeek-V3.2",
                       .requires_credential = true,
                       .capabilities = kChatAndEmbedding});
    presets.push_back({.id = "qianfan",
                       .display_name = "百度千帆（文心）",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://qianfan.baidubce.com/v2",
                       .default_model = "ernie-speed-128k",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "minimax",
                       .display_name = "MiniMax",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.minimaxi.com/v1",
                       .default_model = "MiniMax-M3.1-Flash",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "spark",
                       .display_name = "讯飞星火",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://spark-api-open.xf-yun.com/v1",
                       .default_model = "spark-lite",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "xai",
                       .display_name = "xAI Grok",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.x.ai/v1",
                       .default_model = "grok-4.7",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "groq",
                       .display_name = "Groq",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.groq.com/openai/v1",
                       .default_model = "openai/gpt-oss-120b",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "mistral",
                       .display_name = "Mistral AI",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.mistral.ai/v1",
                       .default_model = "mistral-small-latest",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "openrouter",
                       .display_name = "OpenRouter",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://openrouter.ai/api/v1",
                       .default_model = "openrouter/free",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "ollama",
                       .display_name = "Ollama（本地）",
                       .format = LlmFormat::Ollama,
                       .base_url = "http://127.0.0.1:11434",
                       .default_model = "qwen2.5:7b",
                       .requires_credential = false,
                       .capabilities = kChat});
    presets.push_back({.id = "lmstudio",
                       .display_name = "LM Studio（本地）",
                       .format = LlmFormat::OpenAi,
                       .base_url = "http://127.0.0.1:1234/v1",
                       .default_model = "local-model",
                       .requires_credential = false,
                       .capabilities = kChatAndEmbedding});
    return presets;
}

} // namespace

const std::vector<LlmProviderPreset>& BuiltinLlmPresets() {
    static const std::vector<LlmProviderPreset> presets = BuildPresets();
    return presets;
}

const LlmProviderPreset* FindLlmPreset(std::string_view id) {
    for (const LlmProviderPreset& preset : BuiltinLlmPresets()) {
        if (preset.id == id) {
            return &preset;
        }
    }
    return nullptr;
}

std::size_t AddMissingBuiltinProviders(spot_config& config) {
    std::size_t added = 0;
    for (const LlmProviderPreset& preset : BuiltinLlmPresets()) {
        if (spot_config_find_llm_provider_const(&config, spot_str_from_cstr(preset.id.c_str())) != nullptr) {
            continue;
        }
        spot_llm_provider entry{};
        std::snprintf(entry.id, sizeof(entry.id), "%s", preset.id.c_str());
        std::snprintf(entry.name, sizeof(entry.name), "%s", preset.display_name.c_str());
        std::snprintf(entry.format, sizeof(entry.format), "%s", std::string{LlmFormatName(preset.format)}.c_str());
        std::snprintf(entry.base_url, sizeof(entry.base_url), "%s", preset.base_url.c_str());
        std::snprintf(entry.model, sizeof(entry.model), "%s", preset.default_model.c_str());
        std::snprintf(entry.credential_target, sizeof(entry.credential_target), "%s",
                      LlmCredentialTarget(preset.id).c_str());
        entry.builtin = 1;
        if (spot_config_add_llm_provider(&config, &entry) == SPOT_OK) {
            ++added;
        }
    }
    return added;
}

std::string LlmCredentialTarget(std::string_view provider_id) {
    std::string target = "SpotSearching/ai/";
    target += provider_id;
    return target;
}

} // namespace spot::services
