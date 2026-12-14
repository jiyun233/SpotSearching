#include "spot/services/llm_format.h"

#include <yyjson.h>

#include <cstddef>
#include <string>
#include <vector>

#include "spot/services/llm_json.h"
#include "spot/services/openai_provider.h"

namespace spot::services {
namespace {

constexpr std::string_view kAnthropicVersion = "2023-06-01";
constexpr std::uint32_t kAnthropicDefaultMaxTokens = 1024;

void AddMessage(yyjson_mut_doc* doc, yyjson_mut_val* array, std::string_view role, std::string_view content) {
    yyjson_mut_val* item = yyjson_mut_obj(doc);
    if (item == nullptr || !yyjson_mut_arr_append(array, item)) {
        return;
    }
    yyjson_mut_obj_add_strncpy(doc, item, "role", role.data(), role.size());
    yyjson_mut_obj_add_strncpy(doc, item, "content", content.data(), content.size());
}

/* system 消息单独成字段，其余按顺序进入对话数组。 */
std::string CollectSystemPrompt(const AiChatRequest& request) {
    std::string system;
    for (const AiMessage& message : request.messages) {
        if (message.role == "system") {
            if (!system.empty()) {
                system += "\n\n";
            }
            system += message.content;
        }
    }
    return system;
}

std::string BuildAnthropicBody(const AiChatRequest& request) {
    LlmJsonWriter writer;
    if (!writer.valid()) {
        return {};
    }
    yyjson_mut_doc* doc = writer.doc();
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    if (root == nullptr) {
        return {};
    }
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_strncpy(doc, root, "model", request.model.c_str(), request.model.size());
    /* Anthropic 要求 max_tokens 必填。 */
    yyjson_mut_obj_add_uint(doc, root, "max_tokens",
                            request.max_tokens > 0 ? request.max_tokens : kAnthropicDefaultMaxTokens);
    yyjson_mut_obj_add_real(doc, root, "temperature", request.temperature);

    const std::string system = CollectSystemPrompt(request);
    if (!system.empty()) {
        yyjson_mut_obj_add_strncpy(doc, root, "system", system.c_str(), system.size());
    }

    yyjson_mut_val* messages = yyjson_mut_arr(doc);
    if (messages == nullptr || !yyjson_mut_obj_add_val(doc, root, "messages", messages)) {
        return {};
    }
    for (const AiMessage& message : request.messages) {
        if (message.role == "system") {
            continue;
        }
        AddMessage(doc, messages, message.role == "assistant" ? "assistant" : "user", message.content);
    }
    return writer.Write();
}

std::string BuildGeminiBody(const AiChatRequest& request) {
    LlmJsonWriter writer;
    if (!writer.valid()) {
        return {};
    }
    yyjson_mut_doc* doc = writer.doc();
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    if (root == nullptr) {
        return {};
    }
    yyjson_mut_doc_set_root(doc, root);

    const std::string system = CollectSystemPrompt(request);
    if (!system.empty()) {
        yyjson_mut_val* instruction = yyjson_mut_obj(doc);
        yyjson_mut_val* parts = yyjson_mut_arr(doc);
        yyjson_mut_val* part = yyjson_mut_obj(doc);
        if (instruction != nullptr && parts != nullptr && part != nullptr &&
            yyjson_mut_obj_add_val(doc, root, "systemInstruction", instruction) &&
            yyjson_mut_obj_add_val(doc, instruction, "parts", parts) && yyjson_mut_arr_append(parts, part)) {
            yyjson_mut_obj_add_strncpy(doc, part, "text", system.c_str(), system.size());
        }
    }

    yyjson_mut_val* contents = yyjson_mut_arr(doc);
    if (contents == nullptr || !yyjson_mut_obj_add_val(doc, root, "contents", contents)) {
        return {};
    }
    for (const AiMessage& message : request.messages) {
        if (message.role == "system") {
            continue;
        }
        yyjson_mut_val* item = yyjson_mut_obj(doc);
        yyjson_mut_val* parts = yyjson_mut_arr(doc);
        yyjson_mut_val* part = yyjson_mut_obj(doc);
        if (item == nullptr || parts == nullptr || part == nullptr || !yyjson_mut_arr_append(contents, item) ||
            !yyjson_mut_obj_add_val(doc, item, "parts", parts) || !yyjson_mut_arr_append(parts, part)) {
            return {};
        }
        yyjson_mut_obj_add_strncpy(doc, item, "role", message.role == "assistant" ? "model" : "user",
                                   message.role == "assistant" ? 5 : 4);
        yyjson_mut_obj_add_strncpy(doc, part, "text", message.content.c_str(), message.content.size());
    }

    yyjson_mut_val* generation = yyjson_mut_obj(doc);
    if (generation != nullptr && yyjson_mut_obj_add_val(doc, root, "generationConfig", generation)) {
        yyjson_mut_obj_add_real(doc, generation, "temperature", request.temperature);
        if (request.max_tokens > 0) {
            yyjson_mut_obj_add_uint(doc, generation, "maxOutputTokens", request.max_tokens);
        }
    }
    return writer.Write();
}

std::string BuildOllamaBody(const AiChatRequest& request) {
    LlmJsonWriter writer;
    if (!writer.valid()) {
        return {};
    }
    yyjson_mut_doc* doc = writer.doc();
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    if (root == nullptr) {
        return {};
    }
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_strncpy(doc, root, "model", request.model.c_str(), request.model.size());
    yyjson_mut_obj_add_bool(doc, root, "stream", false);

    yyjson_mut_val* messages = yyjson_mut_arr(doc);
    if (messages == nullptr || !yyjson_mut_obj_add_val(doc, root, "messages", messages)) {
        return {};
    }
    for (const AiMessage& message : request.messages) {
        AddMessage(doc, messages, message.role, message.content);
    }

    yyjson_mut_val* options = yyjson_mut_obj(doc);
    if (options != nullptr && yyjson_mut_obj_add_val(doc, root, "options", options)) {
        yyjson_mut_obj_add_real(doc, options, "temperature", request.temperature);
        if (request.max_tokens > 0) {
            yyjson_mut_obj_add_uint(doc, options, "num_predict", request.max_tokens);
        }
    }
    return writer.Write();
}

void AssignText(AiChatResult& out, yyjson_val* value) {
    if (value != nullptr && yyjson_is_str(value)) {
        out.text.append(yyjson_get_str(value), yyjson_get_len(value));
    }
}

void AssignReason(AiChatResult& out, yyjson_val* value) {
    if (value != nullptr && yyjson_is_str(value)) {
        out.finish_reason.assign(yyjson_get_str(value), yyjson_get_len(value));
    }
}

spot_status ParseAnthropicResponse(std::string_view json, AiChatResult& out) {
    LlmJsonReader reader(json);
    yyjson_val* root = reader.root();
    if (!yyjson_is_obj(root)) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* content = yyjson_obj_get(root, "content");
    if (!yyjson_is_arr(content) || yyjson_arr_size(content) == 0) {
        return SPOT_ERR_PARSE;
    }
    const std::size_t count = yyjson_arr_size(content);
    for (std::size_t position = 0; position < count; ++position) {
        yyjson_val* item = yyjson_arr_get(content, position);
        if (!yyjson_is_obj(item)) {
            continue;
        }
        yyjson_val* type = yyjson_obj_get(item, "type");
        if (type != nullptr && yyjson_is_str(type) && std::string_view(yyjson_get_str(type)) != "text") {
            continue;
        }
        AssignText(out, yyjson_obj_get(item, "text"));
    }
    if (out.text.empty()) {
        return SPOT_ERR_PARSE;
    }
    AssignReason(out, yyjson_obj_get(root, "stop_reason"));
    return SPOT_OK;
}

spot_status ParseGeminiResponse(std::string_view json, AiChatResult& out) {
    LlmJsonReader reader(json);
    yyjson_val* root = reader.root();
    if (!yyjson_is_obj(root)) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* candidates = yyjson_obj_get(root, "candidates");
    if (!yyjson_is_arr(candidates) || yyjson_arr_size(candidates) == 0) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* first = yyjson_arr_get(candidates, 0);
    yyjson_val* content = yyjson_is_obj(first) != 0 ? yyjson_obj_get(first, "content") : nullptr;
    yyjson_val* parts = yyjson_is_obj(content) != 0 ? yyjson_obj_get(content, "parts") : nullptr;
    if (!yyjson_is_arr(parts)) {
        return SPOT_ERR_PARSE;
    }
    const std::size_t count = yyjson_arr_size(parts);
    for (std::size_t position = 0; position < count; ++position) {
        yyjson_val* item = yyjson_arr_get(parts, position);
        if (yyjson_is_obj(item)) {
            AssignText(out, yyjson_obj_get(item, "text"));
        }
    }
    if (out.text.empty()) {
        return SPOT_ERR_PARSE;
    }
    AssignReason(out, yyjson_is_obj(first) != 0 ? yyjson_obj_get(first, "finishReason") : nullptr);
    return SPOT_OK;
}

spot_status ParseOllamaResponse(std::string_view json, AiChatResult& out) {
    LlmJsonReader reader(json);
    yyjson_val* root = reader.root();
    if (!yyjson_is_obj(root)) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* message = yyjson_obj_get(root, "message");
    yyjson_val* content = yyjson_is_obj(message) != 0 ? yyjson_obj_get(message, "content") : nullptr;
    if (content == nullptr || !yyjson_is_str(content)) {
        return SPOT_ERR_PARSE;
    }
    AssignText(out, content);
    AssignReason(out, yyjson_obj_get(root, "done_reason"));
    return SPOT_OK;
}

} // namespace

LlmFormat ParseLlmFormat(std::string_view text) noexcept {
    if (text == "openai") {
        return LlmFormat::OpenAi;
    }
    if (text == "anthropic") {
        return LlmFormat::Anthropic;
    }
    if (text == "gemini") {
        return LlmFormat::Gemini;
    }
    if (text == "ollama") {
        return LlmFormat::Ollama;
    }
    return LlmFormat::Unknown;
}

std::string_view LlmFormatName(LlmFormat format) noexcept {
    switch (format) {
    case LlmFormat::OpenAi:
        return "openai";
    case LlmFormat::Anthropic:
        return "anthropic";
    case LlmFormat::Gemini:
        return "gemini";
    case LlmFormat::Ollama:
        return "ollama";
    case LlmFormat::Unknown:
        break;
    }
    return "unknown";
}

std::string LlmChatEndpoint(LlmFormat format, std::string_view base_url, std::string_view model) {
    if (base_url.empty()) {
        return {};
    }
    switch (format) {
    case LlmFormat::OpenAi:
        return JoinLlmUrl(base_url, "chat/completions");
    case LlmFormat::Anthropic:
        return JoinLlmUrl(base_url, "messages");
    case LlmFormat::Gemini: {
        if (model.empty()) {
            return {};
        }
        std::string path = "models/";
        path += model;
        path += ":generateContent";
        return JoinLlmUrl(base_url, path);
    }
    case LlmFormat::Ollama:
        return JoinLlmUrl(base_url, "api/chat");
    case LlmFormat::Unknown:
        break;
    }
    return {};
}

LlmAuthHeader LlmAuthHeaderFor(LlmFormat format) {
    switch (format) {
    case LlmFormat::OpenAi:
        return LlmAuthHeader{.header = "Authorization", .prefix = "Bearer "};
    case LlmFormat::Anthropic:
        return LlmAuthHeader{.header = "x-api-key", .prefix = {}};
    case LlmFormat::Gemini:
        return LlmAuthHeader{.header = "x-goog-api-key", .prefix = {}};
    case LlmFormat::Ollama:
    case LlmFormat::Unknown:
        break;
    }
    return LlmAuthHeader{};
}

std::vector<std::pair<std::string, std::string>> LlmExtraHeaders(LlmFormat format) {
    if (format == LlmFormat::Anthropic) {
        return {{"anthropic-version", std::string(kAnthropicVersion)}};
    }
    return {};
}

std::string BuildLlmChatBody(LlmFormat format, const AiChatRequest& request) {
    switch (format) {
    case LlmFormat::OpenAi:
        return BuildChatRequestBody(request);
    case LlmFormat::Anthropic:
        return BuildAnthropicBody(request);
    case LlmFormat::Gemini:
        return BuildGeminiBody(request);
    case LlmFormat::Ollama:
        return BuildOllamaBody(request);
    case LlmFormat::Unknown:
        break;
    }
    return {};
}

spot_status ParseLlmChatResponse(LlmFormat format, std::string_view json, AiChatResult& out) {
    out.status = SPOT_ERR_PARSE;
    out.text.clear();
    out.finish_reason.clear();

    spot_status status = SPOT_ERR_UNSUPPORTED;
    switch (format) {
    case LlmFormat::OpenAi:
        status = ParseChatResponse(json, out);
        break;
    case LlmFormat::Anthropic:
        status = ParseAnthropicResponse(json, out);
        break;
    case LlmFormat::Gemini:
        status = ParseGeminiResponse(json, out);
        break;
    case LlmFormat::Ollama:
        status = ParseOllamaResponse(json, out);
        break;
    case LlmFormat::Unknown:
        break;
    }
    if (status == SPOT_OK) {
        out.status = SPOT_OK;
    } else if (status == SPOT_ERR_UNSUPPORTED) {
        out.status = SPOT_ERR_UNSUPPORTED;
    } else {
        out.status = status;
    }
    return status;
}

} // namespace spot::services
