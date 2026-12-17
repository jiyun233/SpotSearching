#ifndef SPOT_SERVICES_SEARCH_COORDINATOR_H
#define SPOT_SERVICES_SEARCH_COORDINATOR_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "spot/core/interop.hpp"
#include "spot/search/result.h"

/*
 * Search Coordinator：渐进式搜索的唯一调度点。
 *
 * 线程约定：
 *   - Submit/Cancel 只允许从同一个线程调用（UI 线程）；
 *   - sink 可能在 worker 线程被调用，UI 层必须自行调度回 UI 线程；
 *   - 每次 Submit 都会使上一个 Query ID 失效，旧结果由 UI 按 id 丢弃；
 *   - coordinator 不拥有 engine/cache，调用方须保证其生命周期更长。
 */
namespace spot::services {

struct SearchItem {
    std::uint64_t id = 0;
    spot_item_kind kind = SPOT_ITEM_UNKNOWN;
    spot_source source = SPOT_SOURCE_FAST;
    spot_match_kind match = SPOT_MATCH_NONE;
    std::uint32_t score = 0;
    std::string title;
    std::string subtitle;
    std::string target;
};

struct SearchPreferences {
    bool applications = true;
    bool files = true;
    bool sort_by_name = false;
};

struct SearchBatch {
    std::uint64_t query_id = 0;
    spot_source source = SPOT_SOURCE_FAST;
    bool is_final = false;
    std::vector<SearchItem> items;
    bool sort_by_name = false;
};

/* L3 扩展点：Windows Search、插件、网络搜索都实现该接口后注册进来。 */
class DeepSearchSource {
  public:
    virtual ~DeepSearchSource() = default;

    virtual std::string_view Name() const noexcept = 0;

    /* 允许阻塞；必须周期性检查 cancel。返回的条目由调用方合并去重。 */
    virtual spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                               std::vector<SearchItem>& out) = 0;
};

class SearchCoordinator {
  public:
    using Sink = std::function<void(const SearchBatch&)>;

    SearchCoordinator(interop::Engine& engine, interop::QueryCache& cache, std::shared_ptr<interop::ThreadPool> pool);
    ~SearchCoordinator();

    SearchCoordinator(const SearchCoordinator&) = delete;
    SearchCoordinator& operator=(const SearchCoordinator&) = delete;

    void SetMaxResults(std::size_t max_results) noexcept;
    std::size_t max_results() const noexcept;

    /*
     * L2 索引源。不转移所有权：调用方必须保证它的生命周期长于 coordinator。
     * 未设置时搜索只走 L0/L1；设置后 L1 批次不再是 final，L2 批次才是。
     */
    void SetIndexSource(interop::SqliteIndex* index) noexcept;
    interop::SqliteIndex* index_source() const noexcept;
    /* run_first：把无需网络、可立即返回的来源排到其他深度来源之前（插件/本地命令）。 */
    void AddDeepSource(std::shared_ptr<DeepSearchSource> source, bool run_first = false);
    void RemoveDeepSource(std::string_view name);
    void SetFileSource(std::shared_ptr<DeepSearchSource> source);
    void SetPreferences(SearchPreferences preferences);

    /* 返回 Query ID；返回 0 表示已停止服务或线程池拒绝提交。 */
    std::uint64_t Submit(std::string_view query, Sink sink);

    /* UI thread: rerun the active query after a data-source snapshot changes.
     * Cancelled/reset/empty queries are never revived. */
    std::uint64_t Refresh();

    void Cancel(std::uint64_t query_id);

    void Shutdown();

    /* 最近一次 Submit 分配的 Query ID，0 表示尚未查询。 */
    std::uint64_t last_query_id() const noexcept;

  private:
    struct Job;

    static void RunJob(void* user, const spot_cancel_source* cancel);
    void Search(const Job& job);
    void Emit(std::uint64_t query_id, spot_source source, bool is_final, const interop::ResultList& results);
    void Emit(SearchBatch batch);
    bool IsCurrent(std::uint64_t query_id) const;

    interop::Engine& engine_;
    interop::QueryCache& cache_;
    std::shared_ptr<interop::ThreadPool> pool_;
    interop::SqliteIndex* index_ = nullptr;
    std::vector<std::shared_ptr<DeepSearchSource>> deep_sources_;
    std::shared_ptr<DeepSearchSource> file_source_;
    SearchPreferences preferences_;
    SearchPreferences active_preferences_;

    mutable std::mutex mutex_;
    std::condition_variable idle_;
    std::unique_ptr<Job> pending_;
    bool worker_scheduled_ = false;
    std::uint64_t last_query_id_ = 0;
    std::shared_ptr<interop::CancelSource> active_cancel_;
    Sink active_sink_;
    std::string active_query_;
    std::size_t max_results_ = 20;
    std::atomic<bool> shutting_down_{false};
};

} // namespace spot::services

#endif // SPOT_SERVICES_SEARCH_COORDINATOR_H
