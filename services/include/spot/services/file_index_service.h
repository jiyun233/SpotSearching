#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "spot/services/index_coordinator.h"
#include "spot/services/search_coordinator.h"

namespace spot::services {

struct FileIndexOptions {
    std::vector<std::filesystem::path> directories;
    std::filesystem::path cache_file;
    bool try_ntfs = true;
    std::vector<std::filesystem::path> excluded_directories;
    /* Directory names skipped when directly under an index root: application
     * data trees that churn constantly without being searchable content. */
    std::vector<std::wstring> excluded_names;
    std::filesystem::path usn_state_file;
    bool use_privileged_service = true;
};

/* Snapshot is a set of immutable per-root shards. A directory change only
 * rebuilds and rewrites the affected shard; unchanged shards are shared. */
struct FileIndexShard {
    std::string root;
    std::uint64_t hash = 0;
    std::shared_ptr<const interop::FileIndex> index;
};

class FileIndexSnapshot final {
  public:
    std::size_t size() const noexcept {
        return size_;
    }
    std::size_t memory_bytes() const noexcept {
        return memory_;
    }
    const std::vector<FileIndexShard>& shards() const noexcept {
        return shards_;
    }

  private:
    friend class FileIndexService;
    std::vector<FileIndexShard> shards_;
    std::size_t size_ = 0;
    std::size_t memory_ = 0;
};

/* 本地预筛出的候选条目：语义搜索用它构造上下文，搜索用它生成结果。 */
struct FileCandidate {
    std::uint64_t id = 0;
    spot_item_kind kind = SPOT_ITEM_UNKNOWN;
    spot_match_kind match = SPOT_MATCH_NONE;
    std::uint32_t score = 0;
    std::string name;
    std::string path;
};

class FileIndexService final : public DeepSearchSource, public IndexCoordinator {
  public:
    explicit FileIndexService(FileIndexOptions options);
    ~FileIndexService() override;

    std::string_view Name() const noexcept override {
        return "native_files";
    }
    spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                       std::vector<SearchItem>& out) override;
    void SetDirectories(std::vector<std::filesystem::path> directories);
    spot_status RegisterDirectory(const std::filesystem::path& directory) override;
    spot_status UnregisterDirectory(const std::filesystem::path& directory) override;
    spot_status Start() override;
    void Stop();
    void SetChangedHandler(std::function<void()> handler);
    void Pause() override;
    void Resume() override;
    spot_status Rebuild() override;
    std::string_view State() const noexcept override;

    std::shared_ptr<const FileIndexSnapshot> Snapshot() const noexcept;

    /* 按相关度从所有分片收集候选；查询为空或没有快照时返回空列表与 SPOT_OK。 */
    spot_status CollectCandidates(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                                  std::vector<FileCandidate>& out) const;

    std::uint64_t generation() const noexcept {
        return generation_.load();
    }

  private:
    enum class StateCode { Idle, Scanning, Paused, Error };
    void Run();
    void Invalidate();
    void SetWorkerState(StateCode state, std::uint64_t revision);
    void NotifyChanged();

    FileIndexOptions options_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    std::shared_ptr<interop::CancelSource> active_cancel_;
    std::function<void()> changed_handler_;
    std::uint64_t revision_ = 1;
    bool stopping_ = false;
    bool paused_ = false;
    std::atomic<StateCode> state_{StateCode::Idle};
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<std::shared_ptr<const FileIndexSnapshot>> snapshot_;
};
} // namespace spot::services
