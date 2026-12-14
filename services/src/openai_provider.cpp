#include "spot/services/openai_provider.h"

#include <yyjson.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "spot/common/log.h"

namespace spot::services {
namespace {

constexpr auto kCancelSlice = std::chrono::milliseconds{25};

std::string JoinUrl(std::string_view base, std::string_view path) {
    std::string url(base);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    url += '/';
    url += path;
    return url;
}

bool SleepCancelable(std::chrono::milliseconds delay, const interop::CancelSource& cancel) {
    const auto deadline = std::chrono::steady_clock::now() + delay;
    while (std::chrono::steady_clock::now() < deadline) {
        if (cancel.cancelled()) {
            return false;
        }
        std::this_thread::sleep_for(kCancelSlice);
    }
    return !cancel.cancelled();
}

spot_status MapHttpStatus(int http_status) noexcept {
    if (http_status >= 200 && http_status < 300) {
        return SPOT_OK;
    }
    if (http_status == 404) {
        return SPOT_ERR_NOT_FOUND;
    }
    if (http_status == 400 || http_status == 401 || http_status == 403 || http_status == 422) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    return SPOT_ERR_IO;
}

bool IsRetryableHttp(int http_status) noexcept {
    return http_status == 408 || http_status == 429 || http_status >= 500;
}

class JsonWriter {
  public:
    JsonWriter() noexcept : doc_(yyjson_mut_doc_new(nullptr)) {}
    ~JsonWriter() {
        if (doc_ != nullptr) {
            yyjson_mut_doc_free(doc_);
        }
    }

    JsonWriter(const JsonWriter&) = delete;
    JsonWriter& operator=(const JsonWriter&) = delete;

    bool valid() const noexcept {
        return doc_ != nullptr;
    }

    yyjson_mut_doc* doc() const noexcept {
        return doc_;
    }

    std::string Write() const {
        if (doc_ == nullptr) {
            return {};
        }
        char* text = yyjson_mut_write(doc_, 0, nullptr);
        if (text == nullptr) {
            return {};
        }
        std::string out(text);
        std::free(text);
        return out;
    }

  private:
    yyjson_mut_doc* doc_ = nullptr;
};

class JsonReader {
  public:
    explicit JsonReader(std::string_view json) : buffer_(json) {
        yyjson_read_err error{};
        doc_ = yyjson_read_opts(buffer_.data(), buffer_.size(), 0, nullptr, &error);
    }

    ~JsonReader() {
        if (doc_ != nullptr) {
            yyjson_doc_free(doc_);
        }
    }

    JsonReader(const JsonReader&) = delete;
    JsonReader& operator=(const JsonReader&) = delete;

    yyjson_val* root() const noexcept {
        return doc_ != nullptr ? yyjson_doc_get_root(doc_) : nullptr;
    }

  private:
    std::string buffer_;
    yyjson_doc* doc_ = nullptr;
};

} // namespace

std::string BuildChatRequestBody(const AiChatRequest& request) {
    JsonWriter writer;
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

    yyjson_mut_val* messages = yyjson_mut_arr(doc);
    if (messages == nullptr || !yyjson_mut_obj_add_val(doc, root, "messages", messages)) {
        return {};
    }
    for (const AiMessage& message : request.messages) {
        yyjson_mut_val* item = yyjson_mut_obj(doc);
        if (item == nullptr) {
            return {};
        }
        yyjson_mut_obj_add_strncpy(doc, item, "role", message.role.c_str(), message.role.size());
        yyjson_mut_obj_add_strncpy(doc, item, "content", message.content.c_str(), message.content.size());
        if (!yyjson_mut_arr_add_val(messages, item)) {
            return {};
        }
    }

    if (request.max_tokens > 0) {
        yyjson_mut_obj_add_uint(doc, root, "max_tokens", request.max_tokens);
    }
    yyjson_mut_obj_add_real(doc, root, "temperature", request.temperature);
    return writer.Write();
}

std::string BuildEmbeddingRequestBody(const AiEmbeddingRequest& request) {
    JsonWriter writer;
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

    yyjson_mut_val* inputs = yyjson_mut_arr(doc);
    if (inputs == nullptr || !yyjson_mut_obj_add_val(doc, root, "input", inputs)) {
        return {};
    }
    for (const std::string& input : request.inputs) {
        if (!yyjson_mut_arr_add_strncpy(doc, inputs, input.c_str(), input.size())) {
            return {};
        }
    }
    return writer.Write();
}

spot_status ParseChatResponse(std::string_view json, AiChatResult& out) {
    out.status = SPOT_ERR_PARSE;
    out.text.clear();
    out.finish_reason.clear();

    JsonReader reader(json);
    yyjson_val* root = reader.root();
    if (!yyjson_is_obj(root)) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* choices = yyjson_obj_get(root, "choices");
    if (!yyjson_is_arr(choices) || yyjson_arr_size(choices) == 0) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* first = yyjson_arr_get(choices, 0);
    if (!yyjson_is_obj(first)) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* message = yyjson_obj_get(first, "message");
    yyjson_val* content = yyjson_is_obj(message) != 0 ? yyjson_obj_get(message, "content") : nullptr;
    if (content == nullptr || !yyjson_is_str(content)) {
        return SPOT_ERR_PARSE;
    }

    out.text.assign(yyjson_get_str(content), yyjson_get_len(content));
    yyjson_val* finish = yyjson_obj_get(first, "finish_reason");
    if (finish != nullptr && yyjson_is_str(finish)) {
        out.finish_reason.assign(yyjson_get_str(finish), yyjson_get_len(finish));
    }
    out.status = SPOT_OK;
    return SPOT_OK;
}

spot_status ParseEmbeddingResponse(std::string_view json, AiEmbeddingResult& out) {
    out.status = SPOT_ERR_PARSE;
    out.vectors.clear();

    JsonReader reader(json);
    yyjson_val* root = reader.root();
    if (!yyjson_is_obj(root)) {
        return SPOT_ERR_PARSE;
    }
    yyjson_val* data = yyjson_obj_get(root, "data");
    if (!yyjson_is_arr(data)) {
        return SPOT_ERR_PARSE;
    }

    const std::size_t count = yyjson_arr_size(data);
    std::vector<std::vector<float>> vectors(count);
    std::vector<bool> filled(count, false);
    for (std::size_t position = 0; position < count; ++position) {
        yyjson_val* item = yyjson_arr_get(data, position);
        if (!yyjson_is_obj(item)) {
            return SPOT_ERR_PARSE;
        }
        yyjson_val* embedding = yyjson_obj_get(item, "embedding");
        if (!yyjson_is_arr(embedding)) {
            return SPOT_ERR_PARSE;
        }

        std::vector<float> vector;
        const std::size_t dimensions = yyjson_arr_size(embedding);
        vector.reserve(dimensions);
        for (std::size_t dimension = 0; dimension < dimensions; ++dimension) {
            yyjson_val* number = yyjson_arr_get(embedding, dimension);
            if (number == nullptr || !yyjson_is_num(number)) {
                return SPOT_ERR_PARSE;
            }
            vector.push_back(static_cast<float>(yyjson_get_num(number)));
        }

        std::size_t slot = position;
        yyjson_val* index = yyjson_obj_get(item, "index");
        if (index != nullptr && yyjson_is_num(index)) {
            const double raw = yyjson_get_num(index);
            if (raw >= 0.0 && raw < static_cast<double>(count)) {
                slot = static_cast<std::size_t>(raw);
            }
        }
        if (filled[slot]) {
            return SPOT_ERR_PARSE;
        }
        filled[slot] = true;
        vectors[slot] = std::move(vector);
    }

    out.vectors = std::move(vectors);
    out.status = SPOT_OK;
    return SPOT_OK;
}

OpenAiCompatibleProvider::OpenAiCompatibleProvider(OpenAiProviderOptions options,
                                                   std::shared_ptr<platform::HttpClient> http,
                                                   std::shared_ptr<platform::CredentialStore> credentials)
    : options_(std::move(options)), http_(std::move(http)), credentials_(std::move(credentials)) {}

std::chrono::milliseconds OpenAiCompatibleProvider::EffectiveTimeout(
    std::chrono::milliseconds requested) const noexcept {
    if (requested.count() <= 0) {
        return options_.timeout;
    }
    if (options_.timeout.count() <= 0) {
        return requested;
    }
    return std::min(requested, options_.timeout);
}

spot_status OpenAiCompatibleProvider::Send(const std::string& path, const std::string& body,
                                           std::chrono::milliseconds timeout, const interop::CancelSource& cancel,
                                           std::string& response_body) {
    if (http_ == nullptr || options_.base_url.empty()) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    platform::HttpRequest request;
    request.method = "POST";
    request.url = JoinUrl(options_.base_url, path);
    request.body = body;
    request.timeout = timeout.count() > 0 ? timeout : options_.timeout;
    request.headers.emplace_back("Content-Type", "application/json");
    request.headers.emplace_back("Accept", "application/json");

    if (!options_.credential_target.empty()) {
        if (credentials_ == nullptr) {
            return SPOT_ERR_NOT_FOUND;
        }
        platform::Credential credential;
        const spot_status status = credentials_->Read(options_.credential_target, credential);
        if (status != SPOT_OK) {
            return status;
        }
        request.headers.emplace_back("Authorization", "Bearer " + credential.secret);
    }

    const std::uint32_t attempts = options_.max_retries + 1;
    spot_status last = SPOT_ERR_INTERNAL;
    for (std::uint32_t attempt = 0; attempt < attempts; ++attempt) {
        if (cancel.cancelled()) {
            return SPOT_ERR_CANCELLED;
        }
        if (attempt > 0 && !SleepCancelable(options_.retry_backoff * attempt, cancel)) {
            return SPOT_ERR_CANCELLED;
        }

        const platform::HttpResponse response = http_->Send(request, &cancel);
        if (response.status != SPOT_OK) {
            if (response.status == SPOT_ERR_CANCELLED) {
                return SPOT_ERR_CANCELLED;
            }
            last = response.status;
            if (response.status == SPOT_ERR_IO && attempt + 1 < attempts) {
                continue;
            }
            return response.status;
        }

        const spot_status mapped = MapHttpStatus(response.http_status);
        if (mapped == SPOT_OK) {
            response_body = response.body;
            return SPOT_OK;
        }
        last = mapped;
        if (IsRetryableHttp(response.http_status) && attempt + 1 < attempts) {
            continue;
        }
        SPOT_LOG_WARN("ai provider %s rejected request: http %d", options_.id.c_str(), response.http_status);
        return mapped;
    }
    return last;
}

AiChatResult OpenAiCompatibleProvider::Chat(const AiChatRequest& request, const interop::CancelSource& cancel) {
    AiChatResult result;
    if (!Supports(AiCapability::Chat)) {
        result.status = SPOT_ERR_UNSUPPORTED;
        return result;
    }
    if (request.messages.empty()) {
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
    effective.timeout = EffectiveTimeout(request.timeout);

    std::string body;
    const spot_status status =
        Send("chat/completions", BuildChatRequestBody(effective), effective.timeout, cancel, body);
    if (status != SPOT_OK) {
        result.status = status;
        return result;
    }

    AiChatResult parsed;
    const spot_status parsed_status = ParseChatResponse(body, parsed);
    if (parsed_status != SPOT_OK) {
        result.status = parsed_status;
        return result;
    }
    return parsed;
}

AiEmbeddingResult OpenAiCompatibleProvider::Embed(const AiEmbeddingRequest& request,
                                                  const interop::CancelSource& cancel) {
    AiEmbeddingResult result;
    if (!Supports(AiCapability::Embedding)) {
        result.status = SPOT_ERR_UNSUPPORTED;
        return result;
    }
    if (request.inputs.empty()) {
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
    effective.timeout = EffectiveTimeout(request.timeout);

    std::string body;
    const spot_status status =
        Send("embeddings", BuildEmbeddingRequestBody(effective), effective.timeout, cancel, body);
    if (status != SPOT_OK) {
        result.status = status;
        return result;
    }

    AiEmbeddingResult parsed;
    const spot_status parsed_status = ParseEmbeddingResponse(body, parsed);
    if (parsed_status != SPOT_OK) {
        result.status = parsed_status;
        return result;
    }
    return parsed;
}

} // namespace spot::services
