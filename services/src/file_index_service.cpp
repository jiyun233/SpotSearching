#include "spot/services/file_index_service.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/file_catalog.h"
#include "spot/platform/privileged_index.h"
#include "spot/platform/utf.h"

namespace spot::services {
namespace {
constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
constexpr std::uint64_t kFnvPrime = 1099511628211ull;

std::uint64_t HashBytes(std::uint64_t hash, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        hash = (hash ^ bytes[i]) * kFnvPrime;
    }
    return hash;
}

std::uint64_t HashValue(std::uint64_t hash, std::uint64_t value) {
    return HashBytes(hash, &value, sizeof(value));
}

std::uint64_t HashText(std::uint64_t hash, std::string_view text) {
    hash = HashValue(hash, static_cast<std::uint64_t>(text.size()));
    return HashBytes(hash, text.data(), text.size());
}

std::uint64_t HashEntry(std::uint64_t hash, std::uint64_t id, std::uint64_t parent, spot_item_kind kind,
                        std::string_view name, std::string_view search_name) {
    hash = HashValue(hash, id);
    hash = HashValue(hash, parent);
    hash = HashValue(hash, static_cast<std::uint64_t>(kind));
    hash = HashText(hash, name);
    return HashText(hash, search_name);
}

std::uint64_t HashIndex(const interop::FileIndex& index, bool& ok) {
    std::uint64_t hash = kFnvOffset;
    ok = true;
    for (std::size_t i = 0; i < index.size(); ++i) {
        spot_file_entry entry{};
        if (index.entry(static_cast<std::uint32_t>(i), entry) != SPOT_OK) {
            ok = false;
            return 0;
        }
        hash = HashEntry(hash, entry.id, entry.parent, entry.kind, interop::View(entry.name),
                         interop::View(entry.search_name));
    }
    return hash;
}

bool Within(const std::wstring& path, const std::wstring& root) {
    return path == root || (path.size() > root.size() && path.starts_with(root) &&
                            (root.ends_with(L"\\") || path[root.size()] == L'\\'));
}

/* Ordinal comparison: directory names are case-insensitive but must not be
 * subject to the current locale's collation. */
bool NameMatches(std::wstring_view name, const std::vector<std::wstring>& candidates) {
    return std::any_of(candidates.begin(), candidates.end(), [&](const std::wstring& candidate) {
        return CompareStringOrdinal(name.data(), static_cast<int>(name.size()), candidate.data(),
                                    static_cast<int>(candidate.size()), TRUE) == CSTR_EQUAL;
    });
}

std::string ShardId(const std::string& root) {
    const std::uint64_t hash = HashBytes(kFnvOffset, root.data(), root.size());
    char buffer[17]{};
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

std::filesystem::path ShardCachePath(const FileIndexOptions& options, const std::string& root, std::size_t roots) {
    if (options.cache_file.empty()) {
        return {};
    }
    if (roots <= 1) {
        return options.cache_file;
    }
    auto path = options.cache_file;
    path.replace_filename(path.filename().string() + "." + ShardId(root) + ".shard");
    return path;
}

/* A cached shard is only accepted when it contains exactly this root and no
 * entry beneath an excluded directory or a noise directory. */
bool ShardMatchesScope(const interop::FileIndex& index, const FileIndexOptions& options, const std::string& root) {
    std::size_t roots = 0;
    bool root_ok = false;
    const bool check_paths = !options.excluded_directories.empty() || !options.excluded_names.empty();
    const std::wstring root_native = platform::FromUtf8(root);
    for (std::size_t i = 0; i < index.size(); ++i) {
        spot_file_entry entry{};
        if (index.entry(static_cast<std::uint32_t>(i), entry) != SPOT_OK) {
            return false;
        }
        if (entry.parent == SPOT_FILE_NO_PARENT) {
            ++roots;
            root_ok = interop::View(entry.name) == root;
        }
        if (entry.kind == SPOT_ITEM_FOLDER && check_paths) {
            std::size_t required = 0;
            index.path(static_cast<std::uint32_t>(i), {}, required);
            std::string text(required, '\0');
            if (index.path(static_cast<std::uint32_t>(i), text, required) != SPOT_OK) {
                return false;
            }
            text.resize(required - 1);
            const auto path = platform::NormalizeFilePath(platform::FromUtf8(text));
            for (const auto& excluded : options.excluded_directories) {
                if (Within(path.native(), excluded.native())) {
                    return false;
                }
            }
            /* Noise directories are direct children of the root; the directory
             * itself is present whenever its contents are. */
            const std::wstring& native = path.native();
            if (!options.excluded_names.empty() && native.size() > root_native.size() &&
                native.starts_with(root_native) && native[root_native.size()] == L'\\') {
                const std::wstring_view rest = std::wstring_view{native}.substr(root_native.size() + 1);
                const auto separator = rest.find(L'\\');
                const std::wstring_view first = separator == std::wstring_view::npos ? rest : rest.substr(0, separator);
                if (NameMatches(first, options.excluded_names)) {
                    return false;
                }
            }
        }
    }
    return roots == 1 && root_ok;
}

spot_status BuildShard(const std::vector<platform::FileCatalogEntry>& entries, std::size_t begin, std::size_t end,
                       const interop::CancelSource& cancel, std::shared_ptr<const interop::FileIndex>& out,
                       std::uint64_t& hash) {
    auto built = std::make_shared<interop::FileIndex>();
    if (!built->valid()) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    hash = kFnvOffset;
    for (std::size_t i = begin; i < end; ++i) {
        if (cancel.cancelled()) {
            return SPOT_ERR_CANCELLED;
        }
        const auto& entry = entries[i];
        if (entry.parent != SPOT_FILE_NO_PARENT && (entry.parent < begin || entry.parent >= i)) {
            return SPOT_ERR_PARSE;
        }
        const std::uint32_t parent = entry.parent == SPOT_FILE_NO_PARENT
                                         ? SPOT_FILE_NO_PARENT
                                         : entry.parent - static_cast<std::uint32_t>(begin);
        const std::string_view search_name =
            entry.search_name.empty() ? std::string_view{entry.name} : std::string_view{entry.search_name};
        hash = HashEntry(hash, entry.id, parent, entry.kind, entry.name, search_name);
        const spot_file_entry row{entry.id, parent, entry.kind, interop::View(entry.name), interop::View(search_name)};
        const spot_status status = built->add(row);
        if (status != SPOT_OK) {
            return status;
        }
    }
    const spot_status status = built->build(&cancel);
    if (status == SPOT_OK) {
        out = std::move(built);
    }
    return status;
}

bool SaveShardCache(const std::filesystem::path& path, const interop::FileIndex& index,
                    const interop::CancelSource& cancel) {
    if (path.empty()) {
        return true;
    }
    std::error_code error;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            return false;
        }
    }
    auto temporary = path;
    temporary += L".tmp";
    const spot_status status = index.save(platform::ToUtf8(temporary.native()), &cancel);
    bool ok = status == SPOT_OK;
    if (ok && !cancel.cancelled()) {
        ok = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    } else {
        ok = false;
    }
    DeleteFileW(temporary.c_str());
    return ok;
}

void CleanupShardCache(const FileIndexOptions& options, const std::set<std::string>& expected) {
    if (options.cache_file.empty() || options.cache_file.parent_path().empty()) {
        return;
    }
    const std::string base = options.cache_file.filename().string();
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(options.cache_file.parent_path(), error)) {
        if (error || !entry.is_regular_file(error)) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        const bool stock = name == base && options.directories.size() > 1;
        const bool shard = name.size() > base.size() + 7 && name.starts_with(base + ".") && name.ends_with(".shard");
        if ((stock || shard) && !expected.contains(name)) {
            std::error_code remove_error;
            std::filesystem::remove(entry.path(), remove_error);
        }
    }
}

bool SameShards(const FileIndexSnapshot& left, const FileIndexSnapshot& right) {
    if (left.shards().size() != right.shards().size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.shards().size(); ++i) {
        if (left.shards()[i].root != right.shards()[i].root || left.shards()[i].hash != right.shards()[i].hash) {
            return false;
        }
    }
    return true;
}

struct ShardBlock {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string root;
    std::uint64_t hash = 0;
    std::shared_ptr<const interop::FileIndex> index;
};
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

std::shared_ptr<const FileIndexSnapshot> FileIndexService::Snapshot() const noexcept {
    return snapshot_.load(std::memory_order_acquire);
}

spot_status FileIndexService::CollectCandidates(std::string_view query, std::size_t limit,
                                                const interop::CancelSource& cancel,
                                                std::vector<FileCandidate>& out) const {
    out.clear();
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    const auto snapshot = Snapshot();
    if (!snapshot || limit == 0 || query.empty()) {
        return SPOT_OK;
    }
    struct Candidate {
        std::size_t shard = 0;
        spot_file_match match{};
        std::uint64_t id = 0;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(std::min<std::size_t>(limit * snapshot->shards().size(), 4096));
    const std::string normalized = platform::NormalizeSearchText(query);
    for (std::size_t s = 0; s < snapshot->shards().size(); ++s) {
        const auto& shard = snapshot->shards()[s];
        if (!shard.index) {
            continue;
        }
        std::vector<spot_file_match> matches(std::min<std::size_t>(limit, 200));
        std::size_t count = 0;
        const spot_status status = shard.index->search(normalized, matches, count, &cancel);
        if (status != SPOT_OK) {
            return status;
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (cancel.cancelled()) {
                out.clear();
                return SPOT_ERR_CANCELLED;
            }
            spot_file_entry entry{};
            if (shard.index->entry(matches[i].ordinal, entry) != SPOT_OK) {
                return SPOT_ERR_INTERNAL;
            }
            candidates.push_back({s, matches[i], entry.id});
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
        if (left.match.score != right.match.score) {
            return left.match.score > right.match.score;
        }
        if (left.id != right.id) {
            return left.id < right.id;
        }
        return left.shard != right.shard ? left.shard < right.shard : left.match.ordinal < right.match.ordinal;
    });
    if (candidates.size() > limit) {
        candidates.resize(limit);
    }
    out.reserve(candidates.size());
    for (const auto& candidate : candidates) {
        const auto& shard = snapshot->shards()[candidate.shard];
        spot_file_entry entry{};
        if (shard.index->entry(candidate.match.ordinal, entry) != SPOT_OK) {
            return SPOT_ERR_INTERNAL;
        }
        std::size_t required = 0;
        shard.index->path(candidate.match.ordinal, {}, required);
        std::string path(required, '\0');
        if (shard.index->path(candidate.match.ordinal, path, required) != SPOT_OK) {
            return SPOT_ERR_INTERNAL;
        }
        path.resize(required - 1);

        FileCandidate item;
        item.id = platform::StablePathId(path);
        item.kind = entry.kind;
        item.match = candidate.match.match;
        item.score = candidate.match.score;
        item.name = interop::View(entry.name);
        item.path = std::move(path);
        out.push_back(std::move(item));
    }
    return SPOT_OK;
}

spot_status FileIndexService::Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                                     std::vector<SearchItem>& out) {
    out.clear();
    std::vector<FileCandidate> candidates;
    const spot_status status = CollectCandidates(query, limit, cancel, candidates);
    if (status != SPOT_OK) {
        out.clear();
        return status;
    }

    out.reserve(candidates.size());
    for (FileCandidate& candidate : candidates) {
        SearchItem item;
        item.id = candidate.id;
        item.kind = candidate.kind;
        item.source = SPOT_SOURCE_INDEX;
        item.match = candidate.match;
        item.score = candidate.score;
        item.title = std::move(candidate.name);
        item.target = std::move(candidate.path);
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
    std::map<std::string, std::shared_ptr<const interop::FileIndex>> saved;
    bool service_checked = false;
    bool service_available = false;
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
                saved.clear();
                service_checked = false;
                service_available = false;
                dirty = true;
                next_build = std::chrono::steady_clock::now();
                active_cancel_ = std::make_shared<interop::CancelSource>();
            }
            cancel = active_cancel_;
        }
        try {
            const bool expect_service = options.use_privileged_service && options.try_ntfs;
            if (!catalog) {
                /* When the privileged service is expected, the local catalog only
                 * watches directories for changes; enumeration comes from the service. */
                catalog = std::make_unique<platform::FileCatalog>(
                    options.directories, options.try_ntfs && !expect_service, options.excluded_directories,
                    options.usn_state_file, options.excluded_names);
            }
            if (restore && !options.cache_file.empty()) {
                restore = false;
                auto restored = std::make_shared<FileIndexSnapshot>();
                for (const auto& directory : options.directories) {
                    if (cancel->cancelled()) {
                        break;
                    }
                    const std::string root = platform::ToUtf8(platform::NormalizeFilePath(directory).native());
                    const auto path = ShardCachePath(options, root, options.directories.size());
                    if (path.empty() || !std::filesystem::exists(path)) {
                        continue;
                    }
                    auto cached = std::make_shared<interop::FileIndex>();
                    if (cached->load(platform::ToUtf8(path.native()), cancel.get()) != SPOT_OK ||
                        !ShardMatchesScope(*cached, options, root)) {
                        continue;
                    }
                    bool hashed = true;
                    const std::uint64_t hash = HashIndex(*cached, hashed);
                    if (!hashed) {
                        continue;
                    }
                    restored->size_ += cached->size();
                    restored->memory_ += cached->memory_bytes();
                    restored->shards_.push_back({root, hash, std::move(cached)});
                    saved[root] = restored->shards_.back().index;
                }
                if (!cancel->cancelled() && !restored->shards().empty()) {
                    bool was_empty = false;
                    {
                        std::lock_guard lock(mutex_);
                        if (revision == revision_ && !paused_ && !stopping_) {
                            was_empty = !snapshot_.load(std::memory_order_acquire);
                            snapshot_.store(restored, std::memory_order_release);
                            generation_.fetch_add(1);
                        }
                    }
                    if (was_empty) {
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
            spot_status status = SPOT_OK;
            bool used_service = false;
            const auto restore_local_catalog = [&] {
                catalog = std::make_unique<platform::FileCatalog>(options.directories, options.try_ntfs,
                                                                  options.excluded_directories, options.usn_state_file,
                                                                  options.excluded_names);
            };
            if (expect_service) {
                if (!service_checked || service_available) {
                    platform::PrivilegedIndexSnapshot remote;
                    const spot_status remote_status = platform::FetchPrivilegedSnapshot(
                        options.directories, options.excluded_directories, options.excluded_names, *cancel, remote);
                    if (remote_status == SPOT_ERR_CANCELLED) {
                        continue;
                    }
                    if (remote_status == SPOT_OK && remote.status == static_cast<std::uint32_t>(SPOT_ERR_CANCELLED)) {
                        continue;
                    }
                    if (remote_status == SPOT_OK && remote.status == static_cast<std::uint32_t>(SPOT_OK)) {
                        service_checked = true;
                        if (!service_available) {
                            service_available = true;
                            SPOT_LOG_INFO("privileged index service available, using NTFS enumeration");
                        }
                        entries = std::move(remote.entries);
                        used_service = true;
                    } else {
                        const bool was_available = service_available;
                        service_checked = true;
                        service_available = false;
                        if (!was_available) {
                            SPOT_LOG_INFO("privileged index service unavailable (%s), using local scan",
                                          spot_status_name(remote_status));
                        }
                        restore_local_catalog();
                    }
                }
            }
            if (!used_service) {
                status = catalog->Collect(*cancel, entries);
            }
            if (status == SPOT_ERR_CANCELLED) {
                continue;
            }
            if (status != SPOT_OK) {
                SetWorkerState(StateCode::Error, revision);
                SPOT_LOG_WARN("file index collect failed (%s)", spot_status_name(status));
                next_build = std::chrono::steady_clock::now() + 5s;
                continue;
            }
            const auto old_snapshot = snapshot_.load(std::memory_order_acquire);
            auto next = std::make_shared<FileIndexSnapshot>();
            bool rebuilt = false;
            for (std::size_t pos = 0; pos < entries.size() && status == SPOT_OK;) {
                if (entries[pos].parent != SPOT_FILE_NO_PARENT) {
                    status = SPOT_ERR_PARSE;
                    break;
                }
                std::size_t end = pos + 1;
                while (end < entries.size() && entries[end].parent != SPOT_FILE_NO_PARENT) {
                    ++end;
                }
                ShardBlock block;
                block.begin = pos;
                block.end = end;
                block.root = entries[pos].name;
                /* Hash is computed while building; reuse the previous shard when
                 * the content is unchanged so unchanged roots cost no rebuild. */
                auto reused = std::shared_ptr<const interop::FileIndex>{};
                std::uint64_t prior_hash = 0;
                bool has_prior = false;
                if (old_snapshot) {
                    for (const auto& shard : old_snapshot->shards()) {
                        if (shard.root == block.root) {
                            reused = shard.index;
                            prior_hash = shard.hash;
                            has_prior = true;
                            break;
                        }
                    }
                }
                if (has_prior && reused) {
                    bool hashed = true;
                    const std::uint64_t hash = HashIndex(*reused, hashed);
                    if (hashed && hash == prior_hash) {
                        /* Verify against fresh entries before trusting the hash. */
                        std::uint64_t fresh = kFnvOffset;
                        for (std::size_t i = pos; i < end; ++i) {
                            const auto& entry = entries[i];
                            if (entry.parent != SPOT_FILE_NO_PARENT && (entry.parent < pos || entry.parent >= i)) {
                                status = SPOT_ERR_PARSE;
                                break;
                            }
                            const std::uint32_t parent = entry.parent == SPOT_FILE_NO_PARENT
                                                             ? SPOT_FILE_NO_PARENT
                                                             : entry.parent - static_cast<std::uint32_t>(pos);
                            const std::string_view search_name = entry.search_name.empty()
                                                                     ? std::string_view{entry.name}
                                                                     : std::string_view{entry.search_name};
                            fresh = HashEntry(fresh, entry.id, parent, entry.kind, entry.name, search_name);
                        }
                        if (status == SPOT_OK && fresh == prior_hash) {
                            block.hash = prior_hash;
                            block.index = std::move(reused);
                        }
                    }
                }
                if (status == SPOT_OK && !block.index) {
                    status = BuildShard(entries, pos, end, *cancel, block.index, block.hash);
                    rebuilt = rebuilt || status == SPOT_OK;
                }
                if (status != SPOT_OK) {
                    break;
                }
                next->size_ += block.index->size();
                next->memory_ += block.index->memory_bytes();
                next->shards_.push_back({block.root, block.hash, std::move(block.index)});
                pos = end;
            }
            entries.clear();
            entries.shrink_to_fit();
            if (status == SPOT_ERR_CANCELLED) {
                continue;
            }
            if (status != SPOT_OK) {
                SetWorkerState(StateCode::Error, revision);
                SPOT_LOG_WARN("file index build failed (%s)", spot_status_name(status));
                next_build = std::chrono::steady_clock::now() + 5s;
                continue;
            }
            bool snapshot_changed = !old_snapshot || !SameShards(*old_snapshot, *next);
            {
                std::lock_guard lock(mutex_);
                if (cancel->cancelled() || revision != revision_ || paused_ || stopping_) {
                    continue;
                }
                if (snapshot_changed) {
                    snapshot_.store(next, std::memory_order_release);
                    generation_.fetch_add(1);
                }
                state_.store(StateCode::Idle);
            }
            dirty = false;
            if (snapshot_changed) {
                NotifyChanged();
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                        .count();
                SPOT_LOG_INFO("file index published: rows=%zu shards=%zu memory=%zu ntfs_volumes=%zu rebuilt=%d "
                              "elapsed_ms=%lld",
                              next->size(), next->shards().size(), next->memory_bytes(), catalog->ntfs_volume_count(),
                              rebuilt ? 1 : 0, static_cast<long long>(elapsed));
            }
            /* Persist only shards whose immutable index object changed. */
            if (!options.cache_file.empty() && !cancel->cancelled()) {
                std::set<std::string> expected;
                for (const auto& shard : next->shards()) {
                    const auto path = ShardCachePath(options, shard.root, options.directories.size());
                    if (path.empty()) {
                        continue;
                    }
                    expected.insert(path.filename().string());
                    const auto found = saved.find(shard.root);
                    if (found == saved.end() || found->second != shard.index) {
                        if (!SaveShardCache(path, *shard.index, *cancel)) {
                            SPOT_LOG_WARN("file index cache write failed for root %s", shard.root.c_str());
                        } else {
                            saved[shard.root] = shard.index;
                        }
                    }
                }
                for (auto it = saved.begin(); it != saved.end();) {
                    if (std::none_of(next->shards().begin(), next->shards().end(),
                                     [&](const auto& shard) { return shard.root == it->first; })) {
                        it = saved.erase(it);
                    } else {
                        ++it;
                    }
                }
                CleanupShardCache(options, expected);
                if (!options.usn_state_file.empty() && !cancel->cancelled()) {
                    const spot_status state_status = catalog->SaveState(*cancel);
                    if (state_status != SPOT_OK && state_status != SPOT_ERR_CANCELLED) {
                        SPOT_LOG_WARN("USN state save failed (%s)", spot_status_name(state_status));
                    }
                }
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
