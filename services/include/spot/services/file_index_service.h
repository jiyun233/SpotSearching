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

    std::shared_ptr<const interop::FileIndex> Snapshot() const noexcept;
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
    std::atomic<std::shared_ptr<const interop::FileIndex>> snapshot_;
};
} // namespace spot::services
