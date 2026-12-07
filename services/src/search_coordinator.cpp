#include "spot/services/search_coordinator.h"

#include <chrono>
#include <utility>

#include "spot/common/log.h"

namespace spot::services {
namespace {

std::uint64_t NowUnixSeconds() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(duration_cast<seconds>(system_clock::now().time_since_epoch()).count());
}

} // namespace

struct SearchCoordinator::Job {
    SearchCoordinator* coordinator = nullptr;
    std::string query;
    std::uint64_t query_id = 0;
    std::shared_ptr<interop::CancelSource> cancel;
};

SearchCoordinator::SearchCoordinator(interop::Engine& engine, interop::QueryCache& cache,
                                     std::shared_ptr<interop::ThreadPool> pool)
    : engine_(engine), cache_(cache), pool_(std::move(pool)) {}

SearchCoordinator::~SearchCoordinator() {
    Shutdown();
}

void SearchCoordinator::SetMaxResults(std::size_t max_results) noexcept {
    if (max_results == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    max_results_ = max_results;
}

std::size_t SearchCoordinator::max_results() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return max_results_;
}

std::uint64_t SearchCoordinator::last_query_id() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_query_id_;
}

void SearchCoordinator::SetIndexSource(interop::SqliteIndex* index) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    index_ = index;
}

interop::SqliteIndex* SearchCoordinator::index_source() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return index_;
}

bool SearchCoordinator::IsCurrent(std::uint64_t query_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return query_id == last_query_id_;
}

std::uint64_t SearchCoordinator::Submit(std::string_view query, Sink sink) {
    if (shutting_down_.load(std::memory_order_acquire)) {
        return 0;
    }

    auto cancel = std::make_shared<interop::CancelSource>();
    std::uint64_t query_id = 0;
    std::size_t limit = 0;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        query_id = ++last_query_id_;
        if (active_cancel_) {
            active_cancel_->cancel();
        }
        active_cancel_ = cancel;
        active_sink_ = std::move(sink);
        limit = max_results_;
    }

    if (query.empty()) {
        interop::ResultList empty;
        Emit(query_id, SPOT_SOURCE_FAST, true, empty);
        return query_id;
    }

    /* L0：同步命中历史缓存，尽可能在新输入的这一帧内就有结果。 */
    {
        interop::ResultList cached;
        const spot_status status = cache_.lookup(query, limit, NowUnixSeconds(), cached);
        if (status == SPOT_OK && !cached.empty()) {
            Emit(query_id, SPOT_SOURCE_CACHE, false, cached);
        }
    }

    /* L1：走线程池，结果回推后由 UI 增量追加。 */
    auto job = std::make_unique<Job>();
    job->coordinator = this;
    job->query.assign(query);
    job->query_id = query_id;
    job->cancel = cancel;

    if (pool_ == nullptr) {
        RunJob(job.release(), cancel->raw());
        return query_id;
    }

    const spot_status submitted = pool_->submit(&SearchCoordinator::RunJob, job.get(), cancel.get());
    if (spot_status_ok(submitted)) {
        job.release();
        return query_id;
    }

    SPOT_LOG_WARN("search task submit failed (%s), falling back to inline execution", spot_status_name(submitted));
    RunJob(job.release(), cancel->raw());
    return query_id;
}

void SearchCoordinator::RunJob(void* user, const spot_cancel_source* cancel) {
    std::unique_ptr<Job> job(static_cast<Job*>(user));
    if (!job || job->coordinator == nullptr) {
        return;
    }

    SearchCoordinator* self = job->coordinator;
    if (self->shutting_down_.load(std::memory_order_acquire) || !self->IsCurrent(job->query_id)) {
        return;
    }

    interop::ResultList results;
    const spot_status status =
        self->engine_.search(job->query, NowUnixSeconds(), self->max_results(), job->cancel.get(), results);
    if (status == SPOT_ERR_CANCELLED) {
        return;
    }
    if (!spot_status_ok(status)) {
        SPOT_LOG_WARN("fast search failed (%s)", spot_status_name(status));
        return;
    }

    /* 二次校验：任务执行期间可能已有新查询到达。 */
    if (!self->IsCurrent(job->query_id)) {
        return;
    }
    (void)cancel;

    interop::SqliteIndex* index = self->index_source();
    /* 有 L2 时 L1 只是第一批：最终结果等索引层补齐后再标记。 */
    self->Emit(job->query_id, SPOT_SOURCE_FAST, index == nullptr, results);
    if (index == nullptr) {
        return;
    }

    interop::ResultList indexed;
    const spot_status index_status =
        index->search(job->query, NowUnixSeconds(), self->max_results(), job->cancel.get(), indexed);
    if (index_status == SPOT_ERR_CANCELLED) {
        return;
    }
    if (!spot_status_ok(index_status)) {
        SPOT_LOG_WARN("索引检索失败（%s）", spot_status_name(index_status));
    }
    if (!self->IsCurrent(job->query_id)) {
        return;
    }
    self->Emit(job->query_id, SPOT_SOURCE_INDEX, true, indexed);
}

void SearchCoordinator::Emit(std::uint64_t query_id, spot_source source, bool is_final,
                             const interop::ResultList& results) {
    SearchBatch batch;
    batch.query_id = query_id;
    batch.source = source;
    batch.is_final = is_final;
    batch.items.reserve(results.size());

    for (std::size_t i = 0; i < results.size(); ++i) {
        const spot_result& raw = results.data()[i];
        SearchItem item;
        item.id = raw.id;
        item.kind = raw.kind;
        item.source = raw.source;
        item.match = raw.match;
        item.score = raw.score;
        item.title.assign(interop::View(raw.title));
        item.subtitle.assign(interop::View(raw.subtitle));
        item.target.assign(interop::View(raw.target));
        batch.items.push_back(std::move(item));
    }

    Sink sink;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_.load(std::memory_order_acquire) || query_id != last_query_id_) {
            return;
        }
        sink = active_sink_;
    }

    if (sink) {
        sink(batch);
    }
}

void SearchCoordinator::Cancel(std::uint64_t query_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (query_id == last_query_id_ && active_cancel_) {
        active_cancel_->cancel();
    }
}

void SearchCoordinator::Shutdown() {
    shutting_down_.store(true, std::memory_order_release);

    std::lock_guard<std::mutex> lock(mutex_);
    if (active_cancel_) {
        active_cancel_->cancel();
    }
    active_sink_ = nullptr;
}

} // namespace spot::services
