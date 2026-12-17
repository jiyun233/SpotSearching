#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "spot/config/config.h"
#include "spot/platform/credential_store.h"
#include "spot/platform/http_client.h"
#include "spot/services/ai_provider.h"
#include "spot/services/ai_service.h"
#include "spot/services/app_discovery.h"
#include "spot/services/llm_format.h"
#include "spot/services/llm_provider.h"
#include "spot/services/llm_provider_catalog.h"
#include "spot/services/semantic_search.h"

namespace {

using spot::interop::CancelSource;
using spot::platform::Credential;
using spot::platform::HttpClient;
using spot::platform::HttpRequest;
using spot::platform::HttpResponse;
using spot::services::AiCapability;
using spot::services::AiChatRequest;
using spot::services::AiChatResult;
using spot::services::AiEmbeddingRequest;
using spot::services::AiMessage;
using spot::services::AiProvider;
using spot::services::AiService;
using spot::services::ConfigurableLlmProvider;
using spot::services::DiscoveredApp;
using spot::services::FileCandidate;
using spot::services::LlmFormat;
using spot::services::LlmProviderOptions;
using spot::services::SemanticContext;
using spot::services::SemanticMatch;
using spot::services::SemanticOptions;
using spot::services::SemanticSearchService;

/* ------------------------------------------------------------------ 测试替身 */

class FakeHttpClient final : public HttpClient {
  public:
    HttpResponse Send(const HttpRequest& request, const CancelSource* cancel) override {
        requests.push_back(request);
        if (cancel != nullptr && cancel->cancelled()) {
            return HttpResponse{.status = SPOT_ERR_CANCELLED, .http_status = 0, .body = {}};
        }
        return HttpResponse{.status = SPOT_OK, .http_status = 200, .body = body};
    }

    std::vector<HttpRequest> requests;
    std::string body;
};

class FakeCredentialStore final : public spot::platform::CredentialStore {
  public:
    spot_status Write(const Credential& credential) override {
        items[credential.target] = credential;
        return SPOT_OK;
    }

    spot_status Read(std::string_view target, Credential& out) override {
        const auto it = items.find(std::string(target));
        if (it == items.end()) {
            return SPOT_ERR_NOT_FOUND;
        }
        out = it->second;
        return SPOT_OK;
    }

    spot_status Delete(std::string_view target) override {
        return items.erase(std::string(target)) > 0 ? SPOT_OK : SPOT_ERR_NOT_FOUND;
    }

    std::map<std::string, Credential> items;
};

class StaticProvider final : public AiProvider {
  public:
    explicit StaticProvider(std::string reply) : reply_(std::move(reply)) {}

    std::string_view Id() const noexcept override {
        return "static";
    }

    std::uint32_t Capabilities() const noexcept override {
        return spot::services::ToMask(AiCapability::Chat);
    }

    AiChatResult Chat(const AiChatRequest& request, const CancelSource&) override {
        seen = request;
        called = true;
        return AiChatResult{.status = SPOT_OK, .text = reply_, .finish_reason = {}};
    }

    std::string reply_;
    AiChatRequest seen;
    bool called = false;
};

std::string HeaderValue(const HttpRequest& request, std::string_view name) {
    for (const auto& header : request.headers) {
        if (header.first == name) {
            return header.second;
        }
    }
    return {};
}

AiChatRequest SampleChat() {
    AiChatRequest request;
    request.model = "test-model";
    request.temperature = 0.25;
    request.max_tokens = 64;
    request.messages.push_back(AiMessage{.role = "system", .content = "sys"});
    request.messages.push_back(AiMessage{.role = "user", .content = "hello"});
    request.messages.push_back(AiMessage{.role = "assistant", .content = "hi"});
    return request;
}

std::vector<FileCandidate> SampleFiles() {
    std::vector<FileCandidate> files;
    files.push_back({.id = 11,
                     .kind = SPOT_ITEM_FILE,
                     .match = SPOT_MATCH_NONE,
                     .score = 900,
                     .name = "report.pdf",
                     .path = "C:\\docs\\report.pdf"});
    files.push_back({.id = 22,
                     .kind = SPOT_ITEM_FOLDER,
                     .match = SPOT_MATCH_NONE,
                     .score = 800,
                     .name = "photos",
                     .path = "C:\\pics\\photos"});
    return files;
}

std::vector<DiscoveredApp> SampleApps() {
    return {DiscoveredApp{.title = "Notepad", .target = "C:\\Windows\\notepad.exe", .keywords = "editor"}};
}

/* ------------------------------------------------------------------ 目录 */

TEST(LlmCatalogTest, ExposesBuiltinPresetsAndCredentialTargets) {
    const auto& presets = spot::services::BuiltinLlmPresets();
    EXPECT_GE(presets.size(), 18u);

    for (const char* id :
         {"openai", "anthropic", "gemini", "deepseek", "qwen", "zhipu", "moonshot", "volcengine", "siliconflow",
          "qianfan", "minimax", "spark", "xai", "groq", "mistral", "openrouter", "ollama", "lmstudio"}) {
        const auto* preset = spot::services::FindLlmPreset(id);
        ASSERT_NE(preset, nullptr) << id;
        EXPECT_FALSE(preset->display_name.empty()) << id;
        EXPECT_FALSE(preset->base_url.empty()) << id;
        EXPECT_FALSE(preset->default_model.empty()) << id;
        EXPECT_NE(preset->format, LlmFormat::Unknown) << id;
    }

    /* id 必须唯一，避免配置与服务商列表互相覆盖。 */
    std::vector<std::string> ids;
    for (const auto& preset : presets) {
        EXPECT_EQ(std::find(ids.begin(), ids.end(), preset.id), ids.end()) << preset.id;
        ids.push_back(preset.id);
    }

    const auto* ollama = spot::services::FindLlmPreset("ollama");
    ASSERT_NE(ollama, nullptr);
    EXPECT_FALSE(ollama->requires_credential);

    const auto* lmstudio = spot::services::FindLlmPreset("lmstudio");
    ASSERT_NE(lmstudio, nullptr);
    EXPECT_FALSE(lmstudio->requires_credential);
    EXPECT_EQ(lmstudio->format, LlmFormat::OpenAi);

    const auto* openai = spot::services::FindLlmPreset("openai");
    ASSERT_NE(openai, nullptr);
    EXPECT_TRUE(openai->requires_credential);
    EXPECT_NE(openai->capabilities & spot::services::ToMask(AiCapability::Embedding), 0u);

    EXPECT_EQ(spot::services::FindLlmPreset("missing"), nullptr);
    EXPECT_EQ(spot::services::LlmCredentialTarget("openai"), "SpotSearching/ai/openai");
}

TEST(LlmCatalogTest, WritesMissingBuiltinProvidersIntoConfig) {
    spot_config* config = spot_config_create_default();
    ASSERT_NE(config, nullptr);

    const auto& presets = spot::services::BuiltinLlmPresets();
    EXPECT_EQ(spot::services::AddMissingBuiltinProviders(*config), presets.size());
    ASSERT_EQ(config->ai_provider_count, presets.size());

    for (const auto& preset : presets) {
        const spot_llm_provider* entry =
            spot_config_find_llm_provider_const(config, spot_str_from_cstr(preset.id.c_str()));
        ASSERT_NE(entry, nullptr) << preset.id;
        EXPECT_STREQ(entry->name, preset.display_name.c_str());
        EXPECT_STREQ(entry->format, std::string{spot::services::LlmFormatName(preset.format)}.c_str());
        EXPECT_STREQ(entry->base_url, preset.base_url.c_str());
        EXPECT_STREQ(entry->model, preset.default_model.c_str());
        EXPECT_STREQ(entry->credential_target, spot::services::LlmCredentialTarget(preset.id).c_str());
        EXPECT_EQ(entry->builtin, 1);
    }

    /* 再次调用不重复添加。 */
    EXPECT_EQ(spot::services::AddMissingBuiltinProviders(*config), 0u);
    EXPECT_EQ(config->ai_provider_count, presets.size());

    /* 已存在同 id 条目时保留用户修改，只补缺失项。 */
    spot_config_clear_llm_providers(config);
    spot_llm_provider custom{};
    std::snprintf(custom.id, sizeof(custom.id), "%s", "openai");
    std::snprintf(custom.name, sizeof(custom.name), "%s", "My OpenAI");
    std::snprintf(custom.format, sizeof(custom.format), "%s", "openai");
    std::snprintf(custom.base_url, sizeof(custom.base_url), "%s", "https://proxy.test/v1");
    std::snprintf(custom.model, sizeof(custom.model), "%s", "gpt-custom");
    custom.builtin = 1;
    ASSERT_EQ(spot_config_add_llm_provider(config, &custom), SPOT_OK);

    EXPECT_EQ(spot::services::AddMissingBuiltinProviders(*config), presets.size() - 1);
    const spot_llm_provider* kept = spot_config_find_llm_provider_const(config, spot_str_from_cstr("openai"));
    ASSERT_NE(kept, nullptr);
    EXPECT_STREQ(kept->name, "My OpenAI");
    EXPECT_STREQ(kept->base_url, "https://proxy.test/v1");
    EXPECT_STREQ(kept->model, "gpt-custom");

    spot_config_destroy(config);
}

/* ------------------------------------------------------------------ 格式 */

TEST(LlmFormatTest, ParsesAndNamesFormats) {
    EXPECT_EQ(spot::services::ParseLlmFormat("openai"), LlmFormat::OpenAi);
    EXPECT_EQ(spot::services::ParseLlmFormat("anthropic"), LlmFormat::Anthropic);
    EXPECT_EQ(spot::services::ParseLlmFormat("gemini"), LlmFormat::Gemini);
    EXPECT_EQ(spot::services::ParseLlmFormat("ollama"), LlmFormat::Ollama);
    EXPECT_EQ(spot::services::ParseLlmFormat("bedrock"), LlmFormat::Unknown);

    EXPECT_EQ(spot::services::LlmFormatName(LlmFormat::Anthropic), "anthropic");
    EXPECT_EQ(spot::services::LlmFormatName(LlmFormat::Unknown), "unknown");
}

TEST(LlmFormatTest, BuildsEndpointsAndAuthPerFormat) {
    EXPECT_EQ(spot::services::LlmChatEndpoint(LlmFormat::OpenAi, "https://api.test/v1", "m"),
              "https://api.test/v1/chat/completions");
    EXPECT_EQ(spot::services::LlmChatEndpoint(LlmFormat::Anthropic, "https://api.test/v1/", "m"),
              "https://api.test/v1/messages");
    EXPECT_EQ(spot::services::LlmChatEndpoint(LlmFormat::Gemini, "https://api.test/v1beta", "gemini-2.0-flash"),
              "https://api.test/v1beta/models/gemini-2.0-flash:generateContent");
    EXPECT_EQ(spot::services::LlmChatEndpoint(LlmFormat::Ollama, "http://127.0.0.1:11434", "m"),
              "http://127.0.0.1:11434/api/chat");

    EXPECT_TRUE(spot::services::LlmChatEndpoint(LlmFormat::OpenAi, "", "m").empty());
    EXPECT_TRUE(spot::services::LlmChatEndpoint(LlmFormat::Gemini, "https://api.test", "").empty());
    EXPECT_TRUE(spot::services::LlmChatEndpoint(LlmFormat::Unknown, "https://api.test", "m").empty());

    EXPECT_EQ(spot::services::LlmAuthHeaderFor(LlmFormat::OpenAi).header, "Authorization");
    EXPECT_EQ(spot::services::LlmAuthHeaderFor(LlmFormat::OpenAi).prefix, "Bearer ");
    EXPECT_EQ(spot::services::LlmAuthHeaderFor(LlmFormat::Anthropic).header, "x-api-key");
    EXPECT_EQ(spot::services::LlmAuthHeaderFor(LlmFormat::Gemini).header, "x-goog-api-key");
    EXPECT_TRUE(spot::services::LlmAuthHeaderFor(LlmFormat::Ollama).header.empty());

    const auto anthropic_headers = spot::services::LlmExtraHeaders(LlmFormat::Anthropic);
    ASSERT_EQ(anthropic_headers.size(), 1u);
    EXPECT_EQ(anthropic_headers.front().first, "anthropic-version");
    EXPECT_TRUE(spot::services::LlmExtraHeaders(LlmFormat::OpenAi).empty());
}

TEST(LlmFormatTest, BuildsRequestBodiesPerFormat) {
    const AiChatRequest request = SampleChat();

    const std::string openai = spot::services::BuildLlmChatBody(LlmFormat::OpenAi, request);
    EXPECT_NE(openai.find("\"messages\""), std::string::npos);
    EXPECT_NE(openai.find("\"role\":\"system\""), std::string::npos);

    const std::string anthropic = spot::services::BuildLlmChatBody(LlmFormat::Anthropic, request);
    EXPECT_NE(anthropic.find("\"system\":\"sys\""), std::string::npos);
    EXPECT_NE(anthropic.find("\"max_tokens\":64"), std::string::npos);
    /* system 消息不能出现在 messages 数组里。 */
    EXPECT_EQ(anthropic.find("\"role\":\"system\""), std::string::npos);
    EXPECT_NE(anthropic.find("\"role\":\"assistant\""), std::string::npos);

    const std::string gemini = spot::services::BuildLlmChatBody(LlmFormat::Gemini, request);
    EXPECT_NE(gemini.find("\"systemInstruction\""), std::string::npos);
    EXPECT_NE(gemini.find("\"role\":\"model\""), std::string::npos);
    EXPECT_NE(gemini.find("\"role\":\"user\""), std::string::npos);
    EXPECT_NE(gemini.find("\"maxOutputTokens\":64"), std::string::npos);

    const std::string ollama = spot::services::BuildLlmChatBody(LlmFormat::Ollama, request);
    EXPECT_NE(ollama.find("\"stream\":false"), std::string::npos);
    EXPECT_NE(ollama.find("\"num_predict\":64"), std::string::npos);
    EXPECT_NE(ollama.find("\"role\":\"system\""), std::string::npos);

    EXPECT_TRUE(spot::services::BuildLlmChatBody(LlmFormat::Unknown, request).empty());
}

TEST(LlmFormatTest, ParsesResponsesPerFormat) {
    AiChatResult result;
    EXPECT_EQ(spot::services::ParseLlmChatResponse(
                  LlmFormat::OpenAi, R"({"choices":[{"message":{"content":"hi"},"finish_reason":"stop"}]})", result),
              SPOT_OK);
    EXPECT_EQ(result.text, "hi");
    EXPECT_EQ(result.finish_reason, "stop");

    result = {};
    EXPECT_EQ(
        spot::services::ParseLlmChatResponse(
            LlmFormat::Anthropic, R"({"content":[{"type":"text","text":"a"},{"type":"text","text":"b"}]})", result),
        SPOT_OK);
    EXPECT_EQ(result.text, "ab");

    result = {};
    EXPECT_EQ(spot::services::ParseLlmChatResponse(
                  LlmFormat::Gemini,
                  R"({"candidates":[{"content":{"parts":[{"text":"x"},{"text":"y"}]},"finishReason":"STOP"}]})",
                  result),
              SPOT_OK);
    EXPECT_EQ(result.text, "xy");
    EXPECT_EQ(result.finish_reason, "STOP");

    result = {};
    EXPECT_EQ(spot::services::ParseLlmChatResponse(LlmFormat::Ollama, R"({"message":{"content":"ok"}})", result),
              SPOT_OK);
    EXPECT_EQ(result.text, "ok");
}

TEST(LlmFormatTest, RejectsMalformedResponses) {
    AiChatResult result;
    EXPECT_EQ(spot::services::ParseLlmChatResponse(LlmFormat::OpenAi, "{}", result), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseLlmChatResponse(LlmFormat::Anthropic, R"({"content":[]})", result), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseLlmChatResponse(LlmFormat::Anthropic, R"({"content":[{"type":"image"}]})", result),
              SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseLlmChatResponse(LlmFormat::Gemini, R"({"candidates":[]})", result), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseLlmChatResponse(LlmFormat::Ollama, R"({"message":{}})", result), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseLlmChatResponse(LlmFormat::Unknown, "{}", result), SPOT_ERR_UNSUPPORTED);
}

/* ------------------------------------------------------------------ 可配置 Provider */

TEST(LlmProviderTest, SendsFormatSpecificRequests) {
    struct Case {
        LlmFormat format;
        const char* expected_url;
        const char* auth_header;
        const char* reply;
    };
    const Case cases[] = {
        {LlmFormat::OpenAi, "https://api.test/v1/chat/completions", "Authorization",
         R"({"choices":[{"message":{"content":"a"}}]})"},
        {LlmFormat::Anthropic, "https://api.test/v1/messages", "x-api-key", R"({"content":[{"text":"a"}]})"},
        {LlmFormat::Gemini, "https://api.test/v1/models/test-model:generateContent", "x-goog-api-key",
         R"({"candidates":[{"content":{"parts":[{"text":"a"}]}}]})"},
        {LlmFormat::Ollama, "http://api.test/api/chat", "", R"({"message":{"content":"a"}})"},
    };

    for (const Case& item : cases) {
        auto http = std::make_shared<FakeHttpClient>();
        http->body = item.reply;
        auto credentials = std::make_shared<FakeCredentialStore>();
        credentials->items["SpotSearching/ai/test"] =
            Credential{.target = "SpotSearching/ai/test", .user = {}, .secret = "sk-123"};

        LlmProviderOptions options;
        options.id = "test";
        options.format = item.format;
        options.base_url = item.format == LlmFormat::Ollama ? "http://api.test" : "https://api.test/v1";
        options.model = "test-model";
        options.credential_target = "SpotSearching/ai/test";

        ConfigurableLlmProvider provider(options, http, credentials);
        const CancelSource cancel;
        const AiChatResult result = provider.Chat(SampleChat(), cancel);

        ASSERT_EQ(result.status, SPOT_OK) << spot::services::LlmFormatName(item.format);
        EXPECT_EQ(result.text, "a");
        ASSERT_EQ(http->requests.size(), 1u);
        EXPECT_EQ(http->requests.front().url, item.expected_url);
        if (item.auth_header[0] != '\0') {
            EXPECT_FALSE(HeaderValue(http->requests.front(), item.auth_header).empty());
        }
    }
}

TEST(LlmProviderTest, OmitsAuthorizationWhenNoCredentialTarget) {
    auto http = std::make_shared<FakeHttpClient>();
    http->body = R"({"choices":[{"message":{"content":"a"}}]})";
    auto credentials = std::make_shared<FakeCredentialStore>();

    LlmProviderOptions options;
    options.base_url = "https://api.test/v1";
    options.model = "m";
    ConfigurableLlmProvider provider(options, http, credentials);

    const CancelSource cancel;
    EXPECT_EQ(provider.Chat(SampleChat(), cancel).status, SPOT_OK);
    EXPECT_TRUE(HeaderValue(http->requests.front(), "Authorization").empty());
}

TEST(LlmProviderTest, EmbedIsOnlyDeclaredForOpenAiFormat) {
    auto http = std::make_shared<FakeHttpClient>();
    http->body = R"({"data":[{"embedding":[1,2],"index":0}]})";
    auto credentials = std::make_shared<FakeCredentialStore>();

    LlmProviderOptions options;
    options.base_url = "https://api.test/v1";
    options.model = "m";
    options.capabilities = spot::services::ToMask(AiCapability::Chat) | spot::services::ToMask(AiCapability::Embedding);

    const CancelSource cancel;
    AiEmbeddingRequest embed;
    embed.inputs.push_back("text");

    options.format = LlmFormat::OpenAi;
    ConfigurableLlmProvider openai(options, http, credentials);
    EXPECT_TRUE(openai.Supports(AiCapability::Embedding));
    EXPECT_EQ(openai.Embed(embed, cancel).status, SPOT_OK);

    options.format = LlmFormat::Anthropic;
    ConfigurableLlmProvider anthropic(options, http, credentials);
    EXPECT_FALSE(anthropic.Supports(AiCapability::Embedding));
    EXPECT_EQ(anthropic.Embed(embed, cancel).status, SPOT_ERR_UNSUPPORTED);
}

TEST(LlmProviderTest, RejectsUnknownFormatAndMissingModel) {
    auto http = std::make_shared<FakeHttpClient>();
    auto credentials = std::make_shared<FakeCredentialStore>();

    LlmProviderOptions options;
    options.format = LlmFormat::Unknown;
    options.base_url = "https://api.test/v1";
    ConfigurableLlmProvider unknown(options, http, credentials);
    const CancelSource cancel;
    EXPECT_EQ(unknown.Chat(SampleChat(), cancel).status, SPOT_ERR_INVALID_ARGUMENT);

    LlmProviderOptions no_model;
    no_model.base_url = "https://api.test/v1";
    ConfigurableLlmProvider missing(no_model, http, credentials);
    AiChatRequest request = SampleChat();
    request.model.clear();
    EXPECT_EQ(missing.Chat(request, cancel).status, SPOT_ERR_INVALID_ARGUMENT);
}

TEST(LlmProviderTest, MakesOptionsFromConfigEntries) {
    spot_llm_provider entry{};
    std::snprintf(entry.id, sizeof(entry.id), "%s", "qwen");
    std::snprintf(entry.format, sizeof(entry.format), "%s", "openai");
    std::snprintf(entry.base_url, sizeof(entry.base_url), "%s", "https://dashscope.test/v1");
    std::snprintf(entry.model, sizeof(entry.model), "%s", "qwen-plus");

    LlmProviderOptions options;
    ASSERT_TRUE(spot::services::MakeLlmProviderOptions(entry, options));
    EXPECT_EQ(options.id, "qwen");
    EXPECT_EQ(options.format, LlmFormat::OpenAi);
    EXPECT_EQ(options.credential_target, "SpotSearching/ai/qwen");

    spot_llm_provider ollama{};
    std::snprintf(ollama.id, sizeof(ollama.id), "%s", "ollama");
    std::snprintf(ollama.format, sizeof(ollama.format), "%s", "ollama");
    std::snprintf(ollama.base_url, sizeof(ollama.base_url), "%s", "http://127.0.0.1:11434");
    LlmProviderOptions local;
    ASSERT_TRUE(spot::services::MakeLlmProviderOptions(ollama, local));
    EXPECT_TRUE(local.credential_target.empty());

    /* OpenAI 兼容格式的本地预设同样不带鉴权，其他 OpenAI 兼容服务仍需凭据。 */
    spot_llm_provider lmstudio{};
    std::snprintf(lmstudio.id, sizeof(lmstudio.id), "%s", "lmstudio");
    std::snprintf(lmstudio.format, sizeof(lmstudio.format), "%s", "openai");
    std::snprintf(lmstudio.base_url, sizeof(lmstudio.base_url), "%s", "http://127.0.0.1:1234/v1");
    std::snprintf(lmstudio.credential_target, sizeof(lmstudio.credential_target), "%s", "SpotSearching/ai/lmstudio");
    LlmProviderOptions local_openai;
    ASSERT_TRUE(spot::services::MakeLlmProviderOptions(lmstudio, local_openai));
    EXPECT_TRUE(local_openai.credential_target.empty());

    spot_llm_provider siliconflow{};
    std::snprintf(siliconflow.id, sizeof(siliconflow.id), "%s", "siliconflow");
    std::snprintf(siliconflow.format, sizeof(siliconflow.format), "%s", "openai");
    std::snprintf(siliconflow.base_url, sizeof(siliconflow.base_url), "%s", "https://api.siliconflow.cn/v1");
    LlmProviderOptions remote_openai;
    ASSERT_TRUE(spot::services::MakeLlmProviderOptions(siliconflow, remote_openai));
    EXPECT_EQ(remote_openai.credential_target, "SpotSearching/ai/siliconflow");

    spot_llm_provider unknown{};
    std::snprintf(unknown.id, sizeof(unknown.id), "%s", "x");
    std::snprintf(unknown.format, sizeof(unknown.format), "%s", "bedrock");
    std::snprintf(unknown.base_url, sizeof(unknown.base_url), "%s", "https://x");
    LlmProviderOptions rejected;
    EXPECT_FALSE(spot::services::MakeLlmProviderOptions(unknown, rejected));

    spot_llm_provider no_url{};
    std::snprintf(no_url.id, sizeof(no_url.id), "%s", "x");
    std::snprintf(no_url.format, sizeof(no_url.format), "%s", "openai");
    EXPECT_FALSE(spot::services::MakeLlmProviderOptions(no_url, rejected));
}

/* ------------------------------------------------------------------ 语义搜索 */

TEST(SemanticSearchTest, BuildsContextWithContinuousLabels) {
    const SemanticContext context = spot::services::BuildSemanticContext("photos", SampleFiles(), SampleApps(), true);
    ASSERT_EQ(context.candidates.size(), 3u);
    EXPECT_EQ(context.candidates[0].label, 1u);
    EXPECT_EQ(context.candidates[1].label, 2u);
    EXPECT_EQ(context.candidates[2].label, 3u);
    EXPECT_EQ(context.candidates[2].kind, SPOT_ITEM_APP);
    EXPECT_EQ(context.candidates[2].name, "Notepad");

    const SemanticContext files_only =
        spot::services::BuildSemanticContext("photos", SampleFiles(), SampleApps(), false);
    EXPECT_EQ(files_only.candidates.size(), 2u);
}

TEST(SemanticSearchTest, BuildsMessagesListingCandidates) {
    const SemanticContext context = spot::services::BuildSemanticContext("photos", SampleFiles(), SampleApps(), true);
    SemanticOptions options;
    options.max_results = 5;

    const std::vector<AiMessage> messages = spot::services::BuildSemanticMessages(context, options);
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_EQ(messages[0].role, "system");
    EXPECT_NE(messages[1].content.find("photos"), std::string::npos);
    EXPECT_NE(messages[1].content.find("C:\\docs\\report.pdf"), std::string::npos);
    EXPECT_NE(messages[1].content.find("Notepad"), std::string::npos);

    SemanticContext empty;
    empty.query = "x";
    EXPECT_TRUE(spot::services::BuildSemanticMessages(empty, options).empty());
}

TEST(SemanticSearchTest, ParsesReplyVariants) {
    const SemanticContext context = spot::services::BuildSemanticContext("photos", SampleFiles(), SampleApps(), true);
    std::vector<SemanticMatch> matches;

    EXPECT_EQ(spot::services::ParseSemanticReply(R"([{"n":3,"why":"app"},{"n":1,"why":"pdf"}])", context, 10, matches),
              SPOT_OK);
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(matches[0].candidate, 2u);
    EXPECT_EQ(matches[0].reason, "app");
    EXPECT_EQ(matches[1].candidate, 0u);

    /* 容忍代码块围栏与前后解释文字。 */
    EXPECT_EQ(
        spot::services::ParseSemanticReply("好的，结果如下：\n```json\n[2, 1]\n```\n以上。", context, 10, matches),
        SPOT_OK);
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(matches[0].candidate, 1u);

    /* 越界、重复与非法编号被丢弃。 */
    EXPECT_EQ(spot::services::ParseSemanticReply(R"([9, 1, 1, 0, -3, "x", 2])", context, 10, matches), SPOT_OK);
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(matches[0].candidate, 0u);
    EXPECT_EQ(matches[1].candidate, 1u);

    /* 结果数量上限生效。 */
    EXPECT_EQ(spot::services::ParseSemanticReply("[1,2,3]", context, 2, matches), SPOT_OK);
    EXPECT_EQ(matches.size(), 2u);
}

TEST(SemanticSearchTest, RejectsReplyWithoutUsableCandidates) {
    const SemanticContext context = spot::services::BuildSemanticContext("photos", SampleFiles(), SampleApps(), true);
    std::vector<SemanticMatch> matches;

    EXPECT_EQ(spot::services::ParseSemanticReply("没有符合条件的文件。", context, 10, matches), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseSemanticReply("[]", context, 10, matches), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseSemanticReply("[99]", context, 10, matches), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseSemanticReply(R"({"n":1})", context, 10, matches), SPOT_ERR_PARSE);
}

TEST(SemanticSearchTest, MapsMatchesInModelOrder) {
    const SemanticContext context = spot::services::BuildSemanticContext("photos", SampleFiles(), SampleApps(), true);
    std::vector<SemanticMatch> matches;
    ASSERT_EQ(spot::services::ParseSemanticReply(R"([{"n":3},{"n":1}])", context, 10, matches), SPOT_OK);

    std::vector<spot::services::SearchItem> items;
    spot::services::MapSemanticMatches(context, matches, items);
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].title, "Notepad");
    EXPECT_EQ(items[0].kind, SPOT_ITEM_APP);
    EXPECT_EQ(items[0].source, SPOT_SOURCE_DEEP);
    EXPECT_EQ(items[1].title, "report.pdf");
    EXPECT_EQ(items[1].id, 11u);
    EXPECT_GT(items[0].score, items[1].score);
}

/* ------------------------------------------------------------------ 服务 */

SemanticSearchService::ContextProvider StaticContextProvider(bool* called = nullptr) {
    return [called](std::string_view query, std::size_t, const CancelSource&, SemanticContext& out) {
        if (called != nullptr) {
            *called = true;
        }
        out = spot::services::BuildSemanticContext(query, SampleFiles(), SampleApps(), true);
        return SPOT_OK;
    };
}

TEST(SemanticSearchServiceTest, DisabledServiceNeverTouchesContextOrProvider) {
    AiService ai;
    bool called = false;
    SemanticOptions options;
    options.trigger_prefix.clear();
    SemanticSearchService service(ai, StaticContextProvider(&called), options);

    std::vector<spot::services::SearchItem> items;
    const CancelSource cancel;
    EXPECT_EQ(service.Search("photos", 10, cancel, items), SPOT_ERR_UNSUPPORTED);
    EXPECT_FALSE(called);
    EXPECT_TRUE(items.empty());
}

TEST(SemanticSearchServiceTest, SkipsQueriesWithoutTriggerPrefix) {
    AiService ai;
    ai.Register(std::make_unique<StaticProvider>("[1]"));
    bool called = false;
    SemanticOptions options; /* 默认前缀 "?" */
    SemanticSearchService service(ai, StaticContextProvider(&called), options);
    service.SetEnabled(true);

    std::vector<spot::services::SearchItem> items;
    const CancelSource cancel;
    EXPECT_EQ(service.Search("photos", 10, cancel, items), SPOT_OK);
    EXPECT_TRUE(items.empty());
    EXPECT_FALSE(called);

    /* 只有前缀没有内容时同样不发请求。 */
    EXPECT_EQ(service.Search("?", 10, cancel, items), SPOT_OK);
    EXPECT_FALSE(called);

    ASSERT_EQ(service.Search("? photos", 10, cancel, items), SPOT_OK);
    EXPECT_EQ(items.size(), 1u);
    EXPECT_TRUE(called);

    /* 中文输入法的全角问号与全角空格同样触发。 */
    items.clear();
    called = false;
    ASSERT_EQ(service.Search("？　photos", 10, cancel, items), SPOT_OK);
    EXPECT_EQ(items.size(), 1u);
    EXPECT_TRUE(called);
}

TEST(SemanticSearchServiceTest, RunsThroughProviderAndMapsResults) {
    AiService ai;
    auto provider = std::make_unique<StaticProvider>(R"([{"n":1,"why":"pdf"}])");
    StaticProvider* raw = provider.get();
    ai.Register(std::move(provider));

    SemanticOptions options;
    options.max_candidates = 50;
    options.trigger_prefix.clear();
    SemanticSearchService service(ai, StaticContextProvider(), options);
    service.SetEnabled(true);

    std::vector<spot::services::SearchItem> items;
    const CancelSource cancel;
    ASSERT_EQ(service.Search("photos", 10, cancel, items), SPOT_OK);
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(items[0].title, "report.pdf");
    EXPECT_TRUE(raw->called);
    EXPECT_EQ(raw->seen.messages.size(), 2u);
    EXPECT_NE(raw->seen.messages[1].content.find("photos"), std::string::npos);
}

TEST(SemanticSearchServiceTest, RejectsEmptyQueryAndCancelledRequests) {
    AiService ai;
    ai.Register(std::make_unique<StaticProvider>("[1]"));

    SemanticOptions options;
    options.trigger_prefix.clear();
    SemanticSearchService service(ai, StaticContextProvider(), options);
    service.SetEnabled(true);

    std::vector<spot::services::SearchItem> items;
    const CancelSource cancel;
    EXPECT_EQ(service.Search("", 10, cancel, items), SPOT_ERR_UNSUPPORTED);

    CancelSource cancelled;
    cancelled.cancel();
    EXPECT_EQ(service.Search("photos", 10, cancelled, items), SPOT_ERR_CANCELLED);
}

TEST(SemanticSearchServiceTest, ReturnsUnsupportedWithoutActiveProvider) {
    AiService ai; /* 注册表为空 */
    SemanticOptions options;
    options.trigger_prefix.clear();
    SemanticSearchService service(ai, StaticContextProvider(), options);
    service.SetEnabled(true);

    std::vector<spot::services::SearchItem> items;
    const CancelSource cancel;
    EXPECT_EQ(service.Search("photos", 10, cancel, items), SPOT_ERR_UNSUPPORTED);
}

TEST(SemanticSearchServiceTest, ReportsProviderFailures) {
    AiService ai;
    ai.Register(std::make_unique<StaticProvider>("[1]"));

    SemanticOptions options;
    options.trigger_prefix.clear();
    SemanticSearchService service(
        ai, [](std::string_view, std::size_t, const CancelSource&, SemanticContext&) { return SPOT_ERR_IO; }, options);
    service.SetEnabled(true);

    std::vector<spot::services::SearchItem> items;
    const CancelSource cancel;
    EXPECT_EQ(service.Search("photos", 10, cancel, items), SPOT_ERR_IO);
    EXPECT_TRUE(items.empty());
}

} // namespace
