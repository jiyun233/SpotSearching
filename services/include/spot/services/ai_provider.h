#ifndef SPOT_SERVICES_AI_PROVIDER_H
#define SPOT_SERVICES_AI_PROVIDER_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"

/*
 * AI Provider 是可选扩展，不属于普通搜索链路：
 *   - AI 未启用时 Registry 为空，普通搜索完全不受影响；
 *   - 本地模型以独立子进程（llama.cpp sidecar）运行，本接口只描述调用语义，
 *     不假设推理发生在主进程内；
 *   - 能力必须逐项声明，不能假设一个模型同时支持 Chat / Embedding；
 *   - 请求必须尊重 cancel 与 timeout，失败用 spot_status 表达，不回传本地化文案。
 */
namespace spot::services {

enum class AiCapability : std::uint32_t {
    None = 0,
    Chat = 1u << 0,
    Embedding = 1u << 1,
    Reranking = 1u << 2,
    QueryUnderstanding = 1u << 3,
};

constexpr std::uint32_t ToMask(AiCapability capability) noexcept {
    return static_cast<std::uint32_t>(capability);
}

struct AiMessage {
    std::string role; /* "system" | "user" | "assistant" */
    std::string content;
};

struct AiChatRequest {
    std::string model;
    std::vector<AiMessage> messages;
    double temperature = 0.0;
    std::uint32_t max_tokens = 0; /* 0 = 不限制 */
    std::chrono::milliseconds timeout{30000};
};

struct AiChatResult {
    spot_status status = SPOT_ERR_UNSUPPORTED;
    std::string text;
    std::string finish_reason;
};

struct AiEmbeddingRequest {
    std::string model;
    std::vector<std::string> inputs;
    std::chrono::milliseconds timeout{30000};
};

struct AiEmbeddingResult {
    spot_status status = SPOT_ERR_UNSUPPORTED;
    std::vector<std::vector<float>> vectors;
};

/* 单轮便捷入口的结果。 */
struct AiResult {
    spot_status status = SPOT_ERR_UNSUPPORTED;
    std::string text;
};

class AiProvider {
  public:
    virtual ~AiProvider() = default;

    /* 与配置中的 ai.provider 对应，例如 "openai-compatible" / "llama-cpp" */
    virtual std::string_view Id() const noexcept = 0;

    virtual std::uint32_t Capabilities() const noexcept = 0;

    virtual bool Supports(AiCapability capability) const noexcept {
        return (Capabilities() & ToMask(capability)) != 0;
    }

    /* 未实现的能力默认返回 SPOT_ERR_UNSUPPORTED，调用方必须先检查 Supports()。 */
    virtual AiChatResult Chat(const AiChatRequest& request, const interop::CancelSource& cancel) {
        (void)request;
        (void)cancel;
        return {};
    }

    virtual AiEmbeddingResult Embed(const AiEmbeddingRequest& request, const interop::CancelSource& cancel) {
        (void)request;
        (void)cancel;
        return {};
    }

    /* 等价于只含一条 user 消息的 Chat。 */
    AiResult Complete(std::string_view prompt, const interop::CancelSource& cancel) {
        AiChatRequest request;
        request.messages.push_back(AiMessage{.role = "user", .content = std::string(prompt)});
        AiChatResult result = Chat(request, cancel);
        return AiResult{.status = result.status, .text = std::move(result.text)};
    }
};

class AiProviderRegistry {
  public:
    void Register(std::unique_ptr<AiProvider> provider) {
        if (provider) {
            providers_.push_back(std::move(provider));
        }
    }

    AiProvider* Find(std::string_view id) const {
        for (const auto& provider : providers_) {
            if (provider->Id() == id) {
                return provider.get();
            }
        }
        return nullptr;
    }

    std::vector<std::string> Ids() const {
        std::vector<std::string> ids;
        ids.reserve(providers_.size());
        for (const auto& provider : providers_) {
            ids.emplace_back(provider->Id());
        }
        return ids;
    }

    std::size_t size() const noexcept {
        return providers_.size();
    }

    bool empty() const noexcept {
        return providers_.empty();
    }

    void Clear() noexcept {
        providers_.clear();
    }

  private:
    std::vector<std::unique_ptr<AiProvider>> providers_;
};

} // namespace spot::services

#endif // SPOT_SERVICES_AI_PROVIDER_H
