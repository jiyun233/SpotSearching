#include "spot/services/llm_transport.h"

#include <algorithm>
#include <thread>
#include <utility>

#include "spot/common/log.h"

namespace spot::services {
namespace {

constexpr auto kCancelSlice = std::chrono::milliseconds{25};

} // namespace

std::string JoinLlmUrl(std::string_view base, std::string_view path) {
    std::string url(base);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    url += '/';
    url += path;
    return url;
}

spot_status MapLlmHttpStatus(int http_status) noexcept {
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

bool IsRetryableLlmHttp(int http_status) noexcept {
    return http_status == 408 || http_status == 429 || http_status >= 500;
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

LlmTransport::LlmTransport(std::shared_ptr<platform::HttpClient> http,
                           std::shared_ptr<platform::CredentialStore> credentials, LlmTransportOptions options)
    : http_(std::move(http)), credentials_(std::move(credentials)), options_(options) {}

std::chrono::milliseconds LlmTransport::EffectiveTimeout(std::chrono::milliseconds requested) const noexcept {
    if (requested.count() <= 0) {
        return options_.timeout;
    }
    if (options_.timeout.count() <= 0) {
        return requested;
    }
    return std::min(requested, options_.timeout);
}

spot_status LlmTransport::Post(std::string_view url, const std::string& body, std::string_view credential_target,
                               const LlmAuthHeader& auth,
                               const std::vector<std::pair<std::string, std::string>>& headers,
                               std::chrono::milliseconds timeout, const interop::CancelSource& cancel,
                               std::string& response_body) {
    if (http_ == nullptr || url.empty()) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    platform::HttpRequest request;
    request.method = "POST";
    request.url = std::string(url);
    request.body = body;
    request.timeout = EffectiveTimeout(timeout);
    request.headers.emplace_back("Content-Type", "application/json");
    request.headers.emplace_back("Accept", "application/json");
    for (const auto& header : headers) {
        request.headers.push_back(header);
    }

    if (!credential_target.empty() && !auth.header.empty()) {
        if (credentials_ == nullptr) {
            return SPOT_ERR_NOT_FOUND;
        }
        platform::Credential credential;
        const spot_status status = credentials_->Read(credential_target, credential);
        if (status != SPOT_OK) {
            return status;
        }
        request.headers.emplace_back(auth.header, auth.prefix + credential.secret);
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

        const spot_status mapped = MapLlmHttpStatus(response.http_status);
        if (mapped == SPOT_OK) {
            response_body = response.body;
            return SPOT_OK;
        }
        last = mapped;
        if (IsRetryableLlmHttp(response.http_status) && attempt + 1 < attempts) {
            continue;
        }
        SPOT_LOG_WARN("llm request rejected: http %d", response.http_status);
        return mapped;
    }
    return last;
}

} // namespace spot::services
