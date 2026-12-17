#include "spot/services/search_coordinator.h"

#include <algorithm>
#include <chrono>
#include <exception>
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
    std::string query;
    std::uint64_t query_id = 0;
    std::shared_ptr<interop::CancelSource> cancel;
    SearchPreferences preferences;
    std::size_t limit = 0;
};

SearchCoordinator::SearchCoordinator(interop::Engine& engine, interop::QueryCache& cache,
                                     std::shared_ptr<interop::ThreadPool> pool)
    : engine_(engine), cache_(cache), pool_(std::move(pool)) {}

SearchCoordinator::~SearchCoordinator() {
    Shutdown();
    /* 队列回调仍会执行并清理，等待它不再访问 this 后才释放服务。 */
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return !worker_scheduled_; });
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

void SearchCoordinator::AddDeepSource(std::shared_ptr<DeepSearchSource> source, bool run_first) {
    if (source) {
        std::lock_guard lock(mutex_);
        /* 数据源按名称唯一：重复注册视为替换，避免同一查询被重复调度或产生重复批次。 */
        const std::string_view name = source->Name();
        std::erase_if(deep_sources_, [name](const auto& existing) { return existing && existing->Name() == name; });
        if (run_first) {
            deep_sources_.insert(deep_sources_.begin(), std::move(source));
        } else {
            deep_sources_.push_back(std::move(source));
        }
    }
}

void SearchCoordinator::RemoveDeepSource(std::string_view name) {
    std::lock_guard lock(mutex_);
    std::erase_if(deep_sources_, [name](const auto& source) { return source && source->Name() == name; });
}

void SearchCoordinator::SetFileSource(std::shared_ptr<DeepSearchSource> source) {
    std::lock_guard lock(mutex_);
    file_source_ = std::move(source);
}

void SearchCoordinator::SetPreferences(SearchPreferences preferences) {
    std::lock_guard lock(mutex_);
    preferences_ = preferences;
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
    SearchPreferences preferences;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        query_id = ++last_query_id_;
        if (active_cancel_) {
            active_cancel_->cancel();
        }
        active_cancel_ = cancel;
        active_sink_ = std::move(sink);
        active_query_.assign(query);
        limit = max_results_;
        preferences = active_preferences_ = preferences_;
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

    /* 每个 coordinator 最多排一个回调；快速输入只替换尚未执行的查询。 */
    auto job = std::make_unique<Job>();
    job->query.assign(query);
    job->query_id = query_id;
    job->cancel = cancel;
    job->limit = limit;
    job->preferences = preferences;

    if (pool_ == nullptr) {
        /* 显式同步模式只供测试/无 UI 的调用方使用。 */
        Search(*job);
        return query_id;
    }

    {
        std::lock_guard lock(mutex_);
        pending_ = std::move(job);
        if (worker_scheduled_) {
            return query_id;
        }
        worker_scheduled_ = true;
    }
    /* 不把 cancel 交给线程池：被取消的查询也必须进入回调完成生命周期清理。 */
    const spot_status submitted = pool_->submit(&SearchCoordinator::RunJob, this, nullptr);
    if (spot_status_ok(submitted)) {
        return query_id;
    }

    {
        std::lock_guard lock(mutex_);
        pending_.reset();
        worker_scheduled_ = false;
        active_cancel_->cancel();
        active_sink_ = nullptr;
        idle_.notify_all();
    }
    SPOT_LOG_WARN("search task submit failed (%s)", spot_status_name(submitted));
    return 0;
}

std::uint64_t SearchCoordinator::Refresh() {
    std::string query;
    Sink sink;
    {
        std::lock_guard lock(mutex_);
        if (shutting_down_.load(std::memory_order_acquire) || !active_cancel_ || active_cancel_->cancelled() ||
            active_query_.empty()) {
            return 0;
        }
        query = active_query_;
        sink = active_sink_;
    }
    return Submit(query, std::move(sink));
}

void SearchCoordinator::RunJob(void* user, const spot_cancel_source*) {
    auto* self = static_cast<SearchCoordinator*>(user);
    for (;;) {
        std::unique_ptr<Job> job;
        {
            std::lock_guard lock(self->mutex_);
            if (!self->pending_) {
                self->worker_scheduled_ = false;
                self->idle_.notify_all();
                return;
            }
            job = std::move(self->pending_);
        }
        try {
            self->Search(*job);
        } catch (const std::exception& error) {
            SPOT_LOG_ERROR("search task failed: %s", error.what());
        } catch (...) {
            SPOT_LOG_ERROR("search task failed");
        }
    }
}

void SearchCoordinator::Search(const Job& job) {
    if (shutting_down_.load(std::memory_order_acquire) || job.cancel->cancelled() || !IsCurrent(job.query_id)) {
        return;
    }

    interop::ResultList results;
    const spot_status status = job.preferences.applications
                                   ? engine_.search(job.query, NowUnixSeconds(), job.limit, job.cancel.get(), results)
                                   : SPOT_OK;
    if (status == SPOT_ERR_CANCELLED) {
        return;
    }
    if (!spot_status_ok(status)) {
        SPOT_LOG_WARN("fast search failed (%s)", spot_status_name(status));
        return;
    }

    /* 二次校验：任务执行期间可能已有新查询到达。 */
    if (!IsCurrent(job.query_id)) {
        return;
    }
    interop::SqliteIndex* index = job.preferences.applications ? index_source() : nullptr;
    std::vector<std::shared_ptr<DeepSearchSource>> sources;
    {
        std::lock_guard lock(mutex_);
        sources = deep_sources_;
        if (job.preferences.files && file_source_) {
            sources.insert(sources.begin(), file_source_);
        }
    }
    /* 有 L2 时 L1 只是第一批：最终结果等索引层补齐后再标记。 */
    Emit(job.query_id, SPOT_SOURCE_FAST, index == nullptr && sources.empty(), results);

    if (index != nullptr) {
        interop::ResultList indexed;
        const spot_status index_status =
            index->search(job.query, NowUnixSeconds(), job.limit, job.cancel.get(), indexed);
        if (index_status == SPOT_ERR_CANCELLED) {
            return;
        }
        if (!spot_status_ok(index_status)) {
            SPOT_LOG_WARN("索引检索失败（%s）", spot_status_name(index_status));
        }
        if (!IsCurrent(job.query_id)) {
            return;
        }
        Emit(job.query_id, SPOT_SOURCE_INDEX, sources.empty(), indexed);
    }
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (job.cancel->cancelled() || !IsCurrent(job.query_id)) {
            return;
        }
        SearchBatch batch;
        batch.query_id = job.query_id;
        batch.source = SPOT_SOURCE_DEEP;
        batch.is_final = i + 1 == sources.size();
        const spot_status deep_status = sources[i]->Search(job.query, job.limit, *job.cancel, batch.items);
        if (deep_status == SPOT_ERR_CANCELLED) {
            return;
        }
        if (deep_status != SPOT_OK) {
            SPOT_LOG_WARN("deep search failed (%s)", spot_status_name(deep_status));
            batch.items.clear();
        }
        if (batch.items.size() > job.limit) {
            batch.items.resize(job.limit);
        }
        Emit(std::move(batch));
    }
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

    Emit(std::move(batch));
}

void SearchCoordinator::Emit(SearchBatch batch) {
    Sink sink;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_.load(std::memory_order_acquire) || batch.query_id != last_query_id_ ||
            (active_cancel_ && active_cancel_->cancelled())) {
            return;
        }
        sink = active_sink_;
        batch.sort_by_name = active_preferences_.sort_by_name;
        if (!active_preferences_.applications || !active_preferences_.files) {
            std::erase_if(batch.items, [this](const SearchItem& item) {
                return (item.kind == SPOT_ITEM_APP && !active_preferences_.applications) ||
                       ((item.kind == SPOT_ITEM_FILE || item.kind == SPOT_ITEM_FOLDER) && !active_preferences_.files);
            });
        }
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
    pending_.reset();
    active_sink_ = nullptr;
}

} // namespace spot::services
