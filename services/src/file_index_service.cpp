#include "spot/services/file_index_service.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <string>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/file_catalog.h"
#include "spot/platform/utf.h"

namespace spot::services {
namespace {
bool SameScope(const interop::FileIndex& index, const FileIndexOptions& options) {
    std::vector<std::filesystem::path> cached;
    for (std::size_t i = 0; i < index.size(); ++i) {
        spot_file_entry entry{};
        if (index.entry(static_cast<std::uint32_t>(i), entry) != SPOT_OK) {
            return false;
        }
        if (entry.parent == SPOT_FILE_NO_PARENT) {
            cached.emplace_back(platform::FromUtf8(interop::View(entry.name)));
        }
        if (entry.kind == SPOT_ITEM_FOLDER && !options.excluded_directories.empty()) {
            std::size_t required = 0;
            index.path(static_cast<std::uint32_t>(i), {}, required);
            std::string text(required, '\0');
            if (index.path(static_cast<std::uint32_t>(i), text, required) != SPOT_OK) {
                return false;
            }
            text.resize(required - 1);
            const auto path = platform::NormalizeFilePath(platform::FromUtf8(text));
            for (const auto& excluded : options.excluded_directories) {
                const auto& name = path.native();
                const auto& root = excluded.native();
                if (name == root || (name.size() > root.size() && name.starts_with(root) &&
                                     (root.ends_with(L"\\") || name[root.size()] == L'\\'))) {
                    return false;
                }
            }
        }
    }
    return platform::NormalizeIndexDirectories(std::move(cached)) == options.directories;
}
} // namespace

FileIndexService::FileIndexService(FileIndexOptions options) : options_(std::move(options)) {
    options_.directories = platform::NormalizeIndexDirectories(std::move(options_.directories));
    options_.excluded_directories = platform::NormalizeIndexDirectories(std::move(options_.excluded_directories));
}
FileIndexService::~FileIndexService() {
    Stop();
}

void FileIndexService::SetChangedHandler(std::function<void()> handler) {
    std::lock_guard lock(mutex_);
    changed_handler_ = std::move(handler);
}

void FileIndexService::NotifyChanged() {
    std::function<void()> handler;
    {
        std::lock_guard lock(mutex_);
        if (!stopping_) {
            handler = changed_handler_;
        }
    }
    if (handler) {
        handler();
    }
}

std::shared_ptr<const interop::FileIndex> FileIndexService::Snapshot() const noexcept {
    return snapshot_.load(std::memory_order_acquire);
}

spot_status FileIndexService::Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                                     std::vector<SearchItem>& out) {
    out.clear();
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    const auto index = Snapshot();
    if (!index || limit == 0) {
        return SPOT_OK;
    }
    std::vector<spot_file_match> matches(std::min<std::size_t>(limit, 200));
    std::size_t count = 0;
    const spot_status status = index->search(platform::NormalizeSearchText(query), matches, count, &cancel);
    if (status != SPOT_OK) {
        return status;
    }
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (cancel.cancelled()) {
            out.clear();
            return SPOT_ERR_CANCELLED;
        }
        const auto& match = matches[i];
        spot_file_entry entry{};
        if (index->entry(match.ordinal, entry) != SPOT_OK) {
            return SPOT_ERR_INTERNAL;
        }
        std::size_t required = 0;
        index->path(match.ordinal, {}, required);
        std::string path(required, '\0');
        if (index->path(match.ordinal, path, required) != SPOT_OK) {
            return SPOT_ERR_INTERNAL;
        }
        path.resize(required - 1);
        SearchItem item;
        item.id = platform::StablePathId(path);
        item.kind = entry.kind;
        item.source = SPOT_SOURCE_INDEX;
        item.match = match.match;
        item.score = match.score;
        item.title = interop::View(entry.name);
        item.target = std::move(path);
        const auto slash = item.target.find_last_of("\\/");
        item.subtitle = slash == std::string::npos ? std::string{} : item.target.substr(0, slash);
        out.push_back(std::move(item));
    }
    return SPOT_OK;
}

void FileIndexService::Invalidate() {
    ++revision_;
    if (!paused_) {
        state_.store(StateCode::Scanning);
    }
    if (active_cancel_) {
        active_cancel_->cancel();
    }
    wake_.notify_all();
}

void FileIndexService::SetDirectories(std::vector<std::filesystem::path> directories) {
    directories = platform::NormalizeIndexDirectories(std::move(directories));
    bool dropped = false;
    {
        std::lock_guard lock(mutex_);
        if (directories == options_.directories) {
            return;
        }
        auto combined = directories;
        combined.insert(combined.end(), options_.directories.begin(), options_.directories.end());
        if (platform::NormalizeIndexDirectories(std::move(combined)) != directories) {
            dropped = snapshot_.exchange(nullptr, std::memory_order_acq_rel) != nullptr;
        }
        options_.directories = std::move(directories);
        Invalidate();
    }
    if (dropped) {
        NotifyChanged();
    }
}

spot_status FileIndexService::RegisterDirectory(const std::filesystem::path& directory) {
    if (directory.empty()) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    std::lock_guard lock(mutex_);
    auto roots = options_.directories;
    roots.push_back(directory);
    options_.directories = platform::NormalizeIndexDirectories(std::move(roots));
    Invalidate();
    return SPOT_OK;
}
spot_status FileIndexService::UnregisterDirectory(const std::filesystem::path& directory) {
    const auto normalized = platform::NormalizeFilePath(directory);
    std::lock_guard lock(mutex_);
    if (std::erase(options_.directories, normalized) == 0) {
        return SPOT_ERR_NOT_FOUND;
    }
    snapshot_.store(nullptr, std::memory_order_release);
    Invalidate();
    return SPOT_OK;
}
spot_status FileIndexService::Start() {
    std::lock_guard lock(mutex_);
    if (worker_.joinable()) {
        return SPOT_ERR_ALREADY_EXISTS;
    }
    stopping_ = false;
    worker_ = std::thread([this] { Run(); });
    return SPOT_OK;
}
void FileIndexService::Stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        if (active_cancel_) {
            active_cancel_->cancel();
        }
        wake_.notify_all();
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    state_.store(StateCode::Idle);
}
void FileIndexService::Pause() {
    std::lock_guard lock(mutex_);
    paused_ = true;
    Invalidate();
    state_.store(StateCode::Paused);
}
void FileIndexService::Resume() {
    std::lock_guard lock(mutex_);
    paused_ = false;
    Invalidate();
}
spot_status FileIndexService::Rebuild() {
    std::lock_guard lock(mutex_);
    Invalidate();
    return SPOT_OK;
}
std::string_view FileIndexService::State() const noexcept {
    switch (state_.load()) {
    case StateCode::Scanning:
        return "scanning";
    case StateCode::Paused:
        return "paused";
    case StateCode::Error:
        return "error";
    default:
        return "idle";
    }
}

void FileIndexService::SetWorkerState(StateCode state, std::uint64_t revision) {
    std::lock_guard lock(mutex_);
    if (!paused_ && !stopping_ && revision == revision_ && active_cancel_ && !active_cancel_->cancelled()) {
        state_.store(state);
    }
}

void FileIndexService::Run() {
    using namespace std::chrono_literals;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_ptr<platform::FileCatalog> catalog;
    std::uint64_t revision = 0;
    FileIndexOptions options;
    auto next_build = std::chrono::steady_clock::now();
    bool dirty = true;
    bool restore = true;
    for (;;) {
        std::shared_ptr<interop::CancelSource> cancel;
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, 100ms, [this, revision] { return stopping_ || (!paused_ && revision_ != revision); });
            if (stopping_) {
                return;
            }
            if (paused_) {
                continue;
            }
            if (revision != revision_) {
                revision = revision_;
                options = options_;
                catalog.reset();
                dirty = true;
                next_build = std::chrono::steady_clock::now();
                active_cancel_ = std::make_shared<interop::CancelSource>();
            }
            cancel = active_cancel_;
        }
        try {
            if (!catalog) {
                catalog = std::make_unique<platform::FileCatalog>(options.directories, options.try_ntfs,
                                                                  options.excluded_directories);
            }
            if (restore && !options.cache_file.empty()) {
                restore = false;
                auto cached = std::make_shared<interop::FileIndex>();
                if (cached->load(platform::ToUtf8(options.cache_file.native()), cancel.get()) == SPOT_OK &&
                    SameScope(*cached, options)) {
                    bool published = false;
                    {
                        std::lock_guard lock(mutex_);
                        if (!cancel->cancelled() && revision == revision_ && !paused_) {
                            snapshot_.store(std::move(cached), std::memory_order_release);
                            generation_.fetch_add(1);
                            published = true;
                        }
                    }
                    if (published) {
                        NotifyChanged();
                    }
                }
            }
            bool changed = false;
            const spot_status changes = catalog->CheckChanges(*cancel, changed);
            if (changes == SPOT_ERR_CANCELLED) {
                continue;
            }
            if (changes != SPOT_OK) {
                SetWorkerState(StateCode::Error, revision);
                continue;
            }
            if (changed && !dirty) {
                dirty = true;
                next_build = std::chrono::steady_clock::now() + 250ms;
            }
            if (!dirty || std::chrono::steady_clock::now() < next_build) {
                continue;
            }
            SetWorkerState(StateCode::Scanning, revision);
            const auto started = std::chrono::steady_clock::now();
            std::vector<platform::FileCatalogEntry> entries;
            spot_status status = catalog->Collect(*cancel, entries);
            auto built = std::make_shared<interop::FileIndex>();
            if (status == SPOT_OK && !built->valid()) {
                status = SPOT_ERR_OUT_OF_MEMORY;
            }
            for (const auto& entry : entries) {
                if (status != SPOT_OK) {
                    break;
                }
                if (cancel->cancelled()) {
                    status = SPOT_ERR_CANCELLED;
                    break;
                }
                const spot_file_entry row{entry.id, entry.parent, entry.kind, interop::View(entry.name),
                                          interop::View(entry.search_name)};
                status = built->add(row);
            }
            entries.clear();
            entries.shrink_to_fit();
            if (status == SPOT_OK) {
                status = built->build(cancel.get());
            }
            if (status == SPOT_ERR_CANCELLED) {
                continue;
            }
            if (status != SPOT_OK) {
                SetWorkerState(StateCode::Error, revision);
                SPOT_LOG_WARN("file index build failed (%s)", spot_status_name(status));
                next_build = std::chrono::steady_clock::now() + 5s;
                continue;
            }
            {
                std::lock_guard lock(mutex_);
                if (cancel->cancelled() || revision != revision_ || paused_ || stopping_) {
                    continue;
                }
                snapshot_.store(built, std::memory_order_release);
                generation_.fetch_add(1);
                state_.store(StateCode::Idle);
            }
            dirty = false;
            NotifyChanged();
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                    .count();
            SPOT_LOG_INFO("file index published: rows=%zu memory=%zu ntfs_volumes=%zu elapsed_ms=%lld", built->size(),
                          built->memory_bytes(), catalog->ntfs_volume_count(), static_cast<long long>(elapsed));
            if (!options.cache_file.empty() && !cancel->cancelled()) {
                auto temporary = options.cache_file;
                temporary += L".tmp";
                status = built->save(platform::ToUtf8(temporary.native()), cancel.get());
                if (status == SPOT_OK && !cancel->cancelled()) {
                    if (!MoveFileExW(temporary.c_str(), options.cache_file.c_str(),
                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                        SPOT_LOG_WARN("file index cache replace failed (%lu)", GetLastError());
                    }
                }
                DeleteFileW(temporary.c_str());
            }
        } catch (const std::exception& error) {
            SPOT_LOG_ERROR("file index worker failed: %s", error.what());
            SetWorkerState(StateCode::Error, revision);
            dirty = true;
            catalog.reset();
            next_build = std::chrono::steady_clock::now() + 5s;
        }
    }
}
} // namespace spot::services
