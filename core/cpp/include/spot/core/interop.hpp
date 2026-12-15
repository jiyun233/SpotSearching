#ifndef SPOT_CORE_INTEROP_HPP
#define SPOT_CORE_INTEROP_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "spot/cache/query_cache.h"
#include "spot/config/config.h"
#include "spot/history/history.h"
#include "spot/index/index.h"
#include "spot/index/file_index.h"
#include "spot/search/engine.h"
#include "spot/scheduler/thread_pool.h"

/*
 * C++20 侧访问 C 核心的唯一入口。
 * 规则：
 *   - 所有句柄都是 RAII，禁止在业务代码里裸用 spot_* 句柄；
 *   - 本文件不抛异常，失败一律通过 spot_status 返回；
 *   - 不把 STL 容器跨过 ABI 传到 C 层。
 */
namespace spot::interop {

inline spot_str View(std::string_view text) noexcept {
    return spot_str_from(text.data(), text.size());
}

inline std::string_view View(spot_str text) noexcept {
    if (text.data == nullptr) {
        return std::string_view{};
    }
    return std::string_view{text.data, text.len};
}

inline spot_item_kind ToItemKind(int value) noexcept {
    return static_cast<spot_item_kind>(value);
}

class ResultList {
  public:
    ResultList() noexcept {
        spot_result_list_init(&list_);
    }
    ~ResultList() {
        spot_result_list_free(&list_);
    }

    ResultList(const ResultList&) = delete;
    ResultList& operator=(const ResultList&) = delete;

    ResultList(ResultList&& other) noexcept : list_(other.list_), storage_(std::move(other.storage_)) {
        spot_result_list_init(&other.list_);
    }

    ResultList& operator=(ResultList&& other) noexcept {
        if (this != &other) {
            spot_result_list_free(&list_);
            list_ = other.list_;
            storage_ = std::move(other.storage_);
            spot_result_list_init(&other.list_);
        }
        return *this;
    }

    spot_result_list* get() noexcept {
        return &list_;
    }
    const spot_result_list* get() const noexcept {
        return &list_;
    }

    std::size_t size() const noexcept {
        return list_.count;
    }
    bool empty() const noexcept {
        return list_.count == 0;
    }
    const spot_result* data() const noexcept {
        return list_.items;
    }

    void clear() noexcept {
        spot_result_list_clear(&list_);
        storage_.reset();
    }
    void sort() noexcept {
        spot_result_list_sort_by_score(&list_);
    }
    std::size_t dedup() noexcept {
        return spot_result_list_dedup_by_id(&list_);
    }
    void truncate(std::size_t limit) noexcept {
        spot_result_list_truncate(&list_, limit);
    }

  private:
    friend class Engine;
    spot_result_list list_{};
    std::shared_ptr<const void> storage_;
};

class CancelSource {
  public:
    CancelSource() : handle_(spot_cancel_source_create()) {}
    ~CancelSource() {
        spot_cancel_source_release(handle_);
    }

    CancelSource(const CancelSource& other) noexcept : handle_(other.handle_) {
        spot_cancel_source_retain(handle_);
    }

    CancelSource& operator=(const CancelSource& other) noexcept {
        if (this != &other) {
            spot_cancel_source_retain(other.handle_);
            spot_cancel_source_release(handle_);
            handle_ = other.handle_;
        }
        return *this;
    }

    CancelSource(CancelSource&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    CancelSource& operator=(CancelSource&& other) noexcept {
        if (this != &other) {
            spot_cancel_source_release(handle_);
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    void cancel() noexcept {
        spot_cancel_source_cancel(handle_);
    }
    bool cancelled() const noexcept {
        return spot_cancel_source_is_cancelled(handle_) != 0;
    }

    spot_cancel_source* raw() const noexcept {
        return handle_;
    }

  private:
    spot_cancel_source* handle_ = nullptr;
};

/* Build on one background thread, then share as const FileIndex. */
class FileIndex {
  public:
    FileIndex() noexcept : handle_(spot_file_index_create()) {}
    ~FileIndex() {
        spot_file_index_destroy(handle_);
    }
    FileIndex(const FileIndex&) = delete;
    FileIndex& operator=(const FileIndex&) = delete;

    bool valid() const noexcept {
        return handle_ != nullptr;
    }
    spot_status add(const spot_file_entry& entry) noexcept {
        return spot_file_index_add(handle_, &entry);
    }
    spot_status build(const CancelSource* cancel = nullptr) noexcept {
        return spot_file_index_build(handle_, cancel ? cancel->raw() : nullptr);
    }
    std::size_t size() const noexcept {
        return spot_file_index_count(handle_);
    }
    std::size_t memory_bytes() const noexcept {
        return spot_file_index_memory_bytes(handle_);
    }
    spot_status entry(std::uint32_t ordinal, spot_file_entry& out) const noexcept {
        return spot_file_index_get(handle_, ordinal, &out);
    }
    spot_status search(std::string_view query, std::span<spot_file_match> matches, std::size_t& count,
                       const CancelSource* cancel = nullptr) const noexcept {
        return spot_file_index_search(handle_, View(query), matches.size(), cancel ? cancel->raw() : nullptr,
                                      matches.data(), &count);
    }
    spot_status path(std::uint32_t ordinal, std::span<char> buffer, std::size_t& required) const noexcept {
        return spot_file_index_path(handle_, ordinal, buffer.data(), buffer.size(), &required);
    }
    spot_status save(const std::string& utf8_path, const CancelSource* cancel = nullptr) const noexcept {
        return spot_file_index_save(handle_, utf8_path.c_str(), cancel ? cancel->raw() : nullptr);
    }
    spot_status load(const std::string& utf8_path, const CancelSource* cancel = nullptr) noexcept {
        spot_file_index* loaded = nullptr;
        const spot_status status = spot_file_index_load(utf8_path.c_str(), cancel ? cancel->raw() : nullptr, &loaded);
        if (status == SPOT_OK) {
            spot_file_index_destroy(handle_);
            handle_ = loaded;
        }
        return status;
    }

  private:
    spot_file_index* handle_ = nullptr;
};

class Engine {
  public:
    Engine() : handle_(spot_fast_engine_create()) {}
    ~Engine() {
        spot_fast_engine_destroy(handle_);
    }

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool valid() const noexcept {
        return handle_ != nullptr;
    }

    spot_status add(const spot_item& item) noexcept {
        const std::unique_lock lock(mutex_);
        return spot_fast_engine_add(handle_, &item);
    }

    /* Build away from the query lock. Results may borrow old strings until emitted. */
    spot_status replace(std::span<const spot_item> items, std::shared_ptr<const void> storage) noexcept {
        std::unique_ptr<spot_fast_engine, decltype(&spot_fast_engine_destroy)> next(spot_fast_engine_create(),
                                                                                    spot_fast_engine_destroy);
        if (!next) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        for (const auto& item : items) {
            if (const auto status = spot_fast_engine_add(next.get(), &item); status != SPOT_OK) {
                return status;
            }
        }
        {
            const std::unique_lock lock(mutex_);
            next.reset(std::exchange(handle_, next.release()));
            storage_.swap(storage);
        }
        return SPOT_OK;
    }

    spot_status remove(std::uint64_t id) noexcept {
        const std::unique_lock lock(mutex_);
        return spot_fast_engine_remove(handle_, id);
    }

    std::size_t size() const noexcept {
        const std::shared_lock lock(mutex_);
        return spot_fast_engine_size(handle_);
    }

    spot_status search(std::string_view query, std::uint64_t now_unix, std::size_t limit, const CancelSource* cancel,
                       ResultList& out) const noexcept {
        const std::shared_lock lock(mutex_);
        if (out.storage_ && out.storage_ != storage_) {
            out.clear();
        }
        out.storage_ = storage_;
        return spot_fast_engine_search(handle_, View(query), now_unix, limit,
                                       cancel != nullptr ? cancel->raw() : nullptr, out.get());
    }

  private:
    spot_fast_engine* handle_ = nullptr;
    std::shared_ptr<const void> storage_;
    /* C 引擎本身无锁：索引写入（后台扫描）与查询读取需要在这里串行化。 */
    mutable std::shared_mutex mutex_;
};

/*
 * L2（SQLite + FTS5）索引。C 层已经保证写串行与读连接隔离，
 * 这里只需要保证析构时没有其他线程还在用句柄。
 */
class SqliteIndex {
  public:
    SqliteIndex() = default;
    ~SqliteIndex() {
        const std::unique_lock lock(mutex_);
        spot_index_destroy(handle_);
        handle_ = nullptr;
    }

    SqliteIndex(const SqliteIndex&) = delete;
    SqliteIndex& operator=(const SqliteIndex&) = delete;

    spot_status open(const std::string& utf8_path) noexcept {
        const std::unique_lock lock(mutex_);
        spot_index_destroy(handle_);
        handle_ = spot_index_open(utf8_path.c_str());
        return handle_ != nullptr ? SPOT_OK : SPOT_ERR_IO;
    }

    bool valid() const noexcept {
        const std::shared_lock lock(mutex_);
        return handle_ != nullptr;
    }

    spot_status upsert(const spot_index_entry* entries, std::size_t count) noexcept {
        const std::unique_lock lock(mutex_);
        return spot_index_upsert(handle_, entries, count);
    }

    spot_status replace_kind(spot_item_kind kind, std::span<const spot_index_entry> entries) noexcept {
        const std::unique_lock lock(mutex_);
        return spot_index_replace_kind(handle_, kind, entries.data(), entries.size());
    }

    spot_status remove(std::uint64_t id) noexcept {
        const std::unique_lock lock(mutex_);
        return spot_index_remove(handle_, id);
    }

    spot_status clear() noexcept {
        const std::unique_lock lock(mutex_);
        return spot_index_clear(handle_);
    }

    std::size_t count() const noexcept {
        const std::shared_lock lock(mutex_);
        return spot_index_count(handle_);
    }

    spot_status search(std::string_view query, std::uint64_t now_unix, std::size_t limit, const CancelSource* cancel,
                       ResultList& out) const noexcept {
        const std::shared_lock lock(mutex_);
        return spot_index_search(handle_, View(query), now_unix, limit, cancel != nullptr ? cancel->raw() : nullptr,
                                 out.get());
    }

  private:
    spot_index* handle_ = nullptr;
    mutable std::shared_mutex mutex_;
};

class QueryCache {
  public:
    explicit QueryCache(std::size_t max_queries) : handle_(spot_query_cache_create(max_queries)) {}
    ~QueryCache() {
        spot_query_cache_destroy(handle_);
    }

    QueryCache(const QueryCache&) = delete;
    QueryCache& operator=(const QueryCache&) = delete;

    bool valid() const noexcept {
        return handle_ != nullptr;
    }

    spot_status record(std::string_view query, const spot_cache_hit& hit, std::uint64_t now_unix) noexcept {
        return spot_query_cache_record(handle_, View(query), &hit, now_unix);
    }

    spot_status lookup(std::string_view query, std::size_t limit, std::uint64_t now_unix, ResultList& out) noexcept {
        return spot_query_cache_lookup(handle_, View(query), limit, now_unix, out.get());
    }

    void clear() noexcept {
        spot_query_cache_clear(handle_);
    }

    std::size_t size() const noexcept {
        return spot_query_cache_size(handle_);
    }

    spot_status save(const std::string& utf8_path) const noexcept {
        return spot_query_cache_save(handle_, utf8_path.c_str());
    }

    /* 失败（NOT_FOUND / PARSE 等）时保持当前缓存内容不变。 */
    spot_status load(const std::string& utf8_path, std::uint64_t now_unix) noexcept {
        return spot_query_cache_load(handle_, utf8_path.c_str(), now_unix);
    }

  private:
    spot_query_cache* handle_ = nullptr;
};

/*
 * 查询历史 / 启动历史（SQLite）。C 层已用句柄内的单锁串行化全部操作；
 * 销毁时调用方必须保证没有其他线程仍在使用该句柄。
 */
class History {
  public:
    History() = default;
    ~History() {
        spot_history_destroy(handle_);
    }

    History(const History&) = delete;
    History& operator=(const History&) = delete;

    bool valid() const noexcept {
        return handle_ != nullptr;
    }

    /* 打开或创建历史库；失败时保持原句柄不变（首次打开失败则 valid() 为 false）。 */
    spot_status open(const std::string& utf8_path) noexcept {
        spot_history* opened = nullptr;
        const spot_status status = spot_history_open_checked(utf8_path.c_str(), &opened);
        if (status == SPOT_OK) {
            spot_history_destroy(handle_);
            handle_ = opened;
        }
        return status;
    }

    spot_status record_query(std::string_view query, std::uint64_t now_unix) noexcept {
        return spot_history_record_query(handle_, View(query), now_unix);
    }

    spot_status record_launch(std::uint64_t id, spot_item_kind kind, std::string_view title, std::string_view subtitle,
                              std::string_view target, std::uint64_t now_unix) noexcept {
        return spot_history_record_launch(handle_, id, kind, View(title), View(subtitle), View(target), now_unix);
    }

    std::size_t query_count() const noexcept {
        return spot_history_query_count(handle_);
    }

    std::size_t launch_count() const noexcept {
        return spot_history_launch_count(handle_);
    }

    /* out 中的字符串借用 C 句柄内部 arena，下一次 recent_* 调用或销毁后失效。 */
    spot_status recent_queries(std::size_t limit, std::span<spot_history_query> out, std::size_t& count) noexcept {
        return spot_history_recent_queries(handle_, limit, out.data(), out.size(), &count);
    }

    spot_status recent_launches(std::size_t limit, std::span<spot_history_launch> out, std::size_t& count) noexcept {
        return spot_history_recent_launches(handle_, limit, out.data(), out.size(), &count);
    }

  private:
    spot_history* handle_ = nullptr;
};

class Config {
  public:
    Config() : handle_(spot_config_create_default()) {}
    ~Config() {
        spot_config_destroy(handle_);
    }

    Config(const Config&) = delete;
    Config& operator=(const Config&) = delete;

    bool valid() const noexcept {
        return handle_ != nullptr;
    }

    spot_config* get() noexcept {
        return handle_;
    }
    const spot_config* get() const noexcept {
        return handle_;
    }

    spot_status load(const std::string& utf8_path) noexcept {
        return spot_config_load_json(handle_, utf8_path.c_str());
    }

    spot_status save(const std::string& utf8_path) const noexcept {
        return spot_config_save_json(handle_, utf8_path.c_str());
    }

    void swap(Config& other) noexcept {
        std::swap(handle_, other.handle_);
    }

  private:
    spot_config* handle_ = nullptr;
};

class ThreadPool {
  public:
    ThreadPool(std::size_t thread_count, std::size_t queue_capacity)
        : handle_(spot_thread_pool_create(thread_count, queue_capacity)) {}

    ~ThreadPool() {
        spot_thread_pool_destroy(handle_);
    }

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    bool valid() const noexcept {
        return handle_ != nullptr;
    }

    spot_status submit(spot_task_fn fn, void* user, CancelSource* cancel) noexcept {
        return spot_thread_pool_submit(handle_, fn, user, cancel != nullptr ? cancel->raw() : nullptr);
    }

    spot_status submit_with_timeout(spot_task_fn fn, void* user, CancelSource* cancel,
                                    std::uint32_t timeout_ms) noexcept {
        return spot_thread_pool_submit_with_timeout(handle_, fn, user, cancel != nullptr ? cancel->raw() : nullptr,
                                                    timeout_ms);
    }

    std::size_t pending() const noexcept {
        return spot_thread_pool_pending(handle_);
    }

    void cancel_pending() noexcept {
        spot_thread_pool_cancel_pending(handle_);
    }

  private:
    spot_thread_pool* handle_ = nullptr;
};

} // namespace spot::interop

#endif // SPOT_CORE_INTEROP_HPP
