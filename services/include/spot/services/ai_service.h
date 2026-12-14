#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "spot/core/interop.hpp"
#include "spot/services/ai_provider.h"

/*
 * AI 入口。约束（boundaries.md 第 9 节）：
 *   - 注册表为空或没有活动 Provider 时立即返回 SPOT_ERR_UNSUPPORTED，不建线程、不发请求；
 *   - Provider 抛出的异常一律转成 SPOT_ERR_INTERNAL，绝不越过本类向外传播；
 *   - 异步任务跑在独立线程池上，不占用搜索线程池；
 *   - AI 失败不改变普通搜索的结果集合。
 */
namespace spot::services {

class AiService {
  public:
    using ChatSink = std::function<void(AiChatResult)>;
    using EmbedSink = std::function<void(AiEmbeddingResult)>;

    explicit AiService(std::size_t worker_count = 1, std::size_t queue_capacity = 16);
    ~AiService();

    AiService(const AiService&) = delete;
    AiService& operator=(const AiService&) = delete;

    /* 第一个注册的 Provider 自动成为活动 Provider。 */
    void Register(std::unique_ptr<AiProvider> provider);

    spot_status SetActive(std::string_view id);
    AiProvider* Active() const;
    std::vector<std::string> Ids() const;
    bool enabled() const noexcept;

    /* 同步调用：只能在 worker 线程使用。 */
    AiChatResult Chat(const AiChatRequest& request, const interop::CancelSource& cancel) const;
    AiEmbeddingResult Embed(const AiEmbeddingRequest& request, const interop::CancelSource& cancel) const;

    /* 异步：sink 在 AI 线程被调用，不得触碰 UI 对象。 */
    spot_status SubmitChat(AiChatRequest request, interop::CancelSource cancel, ChatSink sink);
    spot_status SubmitEmbed(AiEmbeddingRequest request, interop::CancelSource cancel, EmbedSink sink);

  private:
    struct Task {
        AiService* owner = nullptr;
        std::uint64_t id = 0;
        std::function<void()> run;
    };

    spot_status Enqueue(std::unique_ptr<Task> task, interop::CancelSource& cancel);
    static void RunTask(void* user, const spot_cancel_source* cancel);

    mutable std::mutex mutex_;
    AiProviderRegistry registry_;
    std::string active_id_;
    std::uint64_t next_id_ = 1;
    std::unordered_map<std::uint64_t, std::unique_ptr<Task>> pending_;
    interop::ThreadPool pool_; /* 最后声明：析构时最先销毁，确保任务不再访问 pending_ */
};

} // namespace spot::services
