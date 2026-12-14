#include "spot/services/llm_provider_catalog.h"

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
                       .capabilities = kChat});
    presets.push_back({.id = "zhipu",
                       .display_name = "智谱 GLM",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://open.bigmodel.cn/api/paas/v4",
                       .default_model = "glm-4-flash",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "moonshot",
                       .display_name = "Moonshot Kimi",
                       .format = LlmFormat::OpenAi,
                       .base_url = "https://api.moonshot.cn/v1",
                       .default_model = "moonshot-v1-8k",
                       .requires_credential = true,
                       .capabilities = kChat});
    presets.push_back({.id = "ollama",
                       .display_name = "Ollama（本地）",
                       .format = LlmFormat::Ollama,
                       .base_url = "http://127.0.0.1:11434",
                       .default_model = "qwen2.5:7b",
                       .requires_credential = false,
                       .capabilities = kChat});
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

std::string LlmCredentialTarget(std::string_view provider_id) {
    std::string target = "SpotSearching/ai/";
    target += provider_id;
    return target;
}

} // namespace spot::services
