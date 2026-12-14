#include "spot/services/ai_service.h"

#include <exception>
#include <string>
#include <utility>

#include "spot/common/log.h"

namespace spot::services {

AiService::AiService(std::size_t worker_count, std::size_t queue_capacity)
    : pool_(worker_count == 0 ? 1 : worker_count, queue_capacity == 0 ? 16 : queue_capacity) {}

AiService::~AiService() = default;

void AiService::Register(std::unique_ptr<AiProvider> provider) {
    if (!provider) {
        return;
    }
    const std::string id(provider->Id());
    const std::lock_guard lock(mutex_);
    registry_.Register(std::move(provider));
    if (active_id_.empty()) {
        active_id_ = id;
    }
}

spot_status AiService::SetActive(std::string_view id) {
    const std::lock_guard lock(mutex_);
    if (registry_.Find(id) == nullptr) {
        return SPOT_ERR_NOT_FOUND;
    }
    active_id_ = std::string(id);
    return SPOT_OK;
}

AiProvider* AiService::Active() const {
    const std::lock_guard lock(mutex_);
    return active_id_.empty() ? nullptr : registry_.Find(active_id_);
}

std::vector<std::string> AiService::Ids() const {
    const std::lock_guard lock(mutex_);
    return registry_.Ids();
}

bool AiService::enabled() const noexcept {
    const std::lock_guard lock(mutex_);
    return !active_id_.empty() && registry_.Find(active_id_) != nullptr;
}

AiChatResult AiService::Chat(const AiChatRequest& request, const interop::CancelSource& cancel) const {
    AiChatResult result;
    AiProvider* provider = Active();
    if (provider == nullptr) {
        result.status = SPOT_ERR_UNSUPPORTED;
        return result;
    }
    if (cancel.cancelled()) {
        result.status = SPOT_ERR_CANCELLED;
        return result;
    }

    try {
        return provider->Chat(request, cancel);
    } catch (const std::exception& error) {
        SPOT_LOG_ERROR("ai provider %s chat threw: %s", std::string(provider->Id()).c_str(), error.what());
    } catch (...) {
        SPOT_LOG_ERROR("ai provider chat threw an unknown exception");
    }
    result.status = SPOT_ERR_INTERNAL;
    return result;
}

AiEmbeddingResult AiService::Embed(const AiEmbeddingRequest& request, const interop::CancelSource& cancel) const {
    AiEmbeddingResult result;
    AiProvider* provider = Active();
    if (provider == nullptr) {
        result.status = SPOT_ERR_UNSUPPORTED;
        return result;
    }
    if (cancel.cancelled()) {
        result.status = SPOT_ERR_CANCELLED;
        return result;
    }

    try {
        return provider->Embed(request, cancel);
    } catch (const std::exception& error) {
        SPOT_LOG_ERROR("ai provider %s embed threw: %s", std::string(provider->Id()).c_str(), error.what());
    } catch (...) {
        SPOT_LOG_ERROR("ai provider embed threw an unknown exception");
    }
    result.status = SPOT_ERR_INTERNAL;
    return result;
}

spot_status AiService::SubmitChat(AiChatRequest request, interop::CancelSource cancel, ChatSink sink) {
    if (!enabled()) {
        return SPOT_ERR_UNSUPPORTED;
    }
    if (!sink) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (!pool_.valid()) {
        return SPOT_ERR_INTERNAL;
    }

    auto task = std::make_unique<Task>();
    task->owner = this;
    task->run = [this, request = std::move(request), cancel, sink = std::move(sink)]() mutable {
        sink(Chat(request, cancel));
    };
    return Enqueue(std::move(task), cancel);
}

spot_status AiService::SubmitEmbed(AiEmbeddingRequest request, interop::CancelSource cancel, EmbedSink sink) {
    if (!enabled()) {
        return SPOT_ERR_UNSUPPORTED;
    }
    if (!sink) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (!pool_.valid()) {
        return SPOT_ERR_INTERNAL;
    }

    auto task = std::make_unique<Task>();
    task->owner = this;
    task->run = [this, request = std::move(request), cancel, sink = std::move(sink)]() mutable {
        sink(Embed(request, cancel));
    };
    return Enqueue(std::move(task), cancel);
}

spot_status AiService::Enqueue(std::unique_ptr<Task> task, interop::CancelSource& cancel) {
    Task* raw = task.get();
    {
        const std::lock_guard lock(mutex_);
        task->id = next_id_++;
        pending_.emplace(task->id, std::move(task));
    }

    const spot_status status = pool_.submit(&AiService::RunTask, raw, &cancel);
    if (status != SPOT_OK) {
        /* 任务未入队，池不会执行它：在这里回收，避免泄漏。 */
        const std::lock_guard lock(mutex_);
        pending_.erase(raw->id);
    }
    return status;
}

void AiService::RunTask(void* user, const spot_cancel_source* cancel) {
    (void)cancel;
    Task* task = static_cast<Task*>(user);
    if (task == nullptr || task->owner == nullptr) {
        return;
    }
    AiService* self = task->owner;

    std::unique_ptr<Task> owned;
    {
        const std::lock_guard lock(self->mutex_);
        const auto it = self->pending_.find(task->id);
        if (it == self->pending_.end()) {
            return;
        }
        owned = std::move(it->second);
        self->pending_.erase(it);
    }

    try {
        owned->run();
    } catch (const std::exception& error) {
        SPOT_LOG_ERROR("ai task sink threw: %s", error.what());
    } catch (...) {
        SPOT_LOG_ERROR("ai task sink threw an unknown exception");
    }
}

} // namespace spot::services
