#include "spot/services/embedding_search.h"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <unordered_set>
#include <utility>

#include "spot/common/log.h"
#include "spot/platform/utf.h"

namespace spot::services {
namespace {

std::string FileNameOf(std::string_view path) {
    const auto slash = path.find_last_of("\\/");
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

std::string ParentOf(std::string_view path) {
    const auto slash = path.find_last_of("\\/");
    return slash == std::string_view::npos ? std::string{} : std::string(path.substr(0, slash));
}

bool ValidVectors(const AiEmbeddingResult& result, std::size_t expected_count) {
    if (result.vectors.size() != expected_count || result.vectors.empty()) {
        return false;
    }
    const std::size_t dimension = result.vectors.front().size();
    if (dimension == 0) {
        return false;
    }
    for (const auto& vector : result.vectors) {
        if (vector.size() != dimension) {
            return false;
        }
    }
    return true;
}

} // namespace

EmbeddingSearchService::EmbeddingSearchService(AiService& ai, std::filesystem::path vector_file,
                                               EmbeddingSearchOptions options)
    : ai_(ai), vector_file_(std::move(vector_file)), options_(std::move(options)) {}

spot_status EmbeddingSearchService::Load() {
    const spot_status status = index_.Load(vector_file_);
    if (status == SPOT_ERR_NOT_FOUND) {
        index_.Clear();
        return SPOT_OK;
    }
    return status;
}

spot_status EmbeddingSearchService::Save() const {
    return index_.Save(vector_file_);
}

void EmbeddingSearchService::SetEnabled(bool enabled) noexcept {
    enabled_.store(enabled);
}

bool EmbeddingSearchService::enabled() const noexcept {
    return enabled_.load();
}

void EmbeddingSearchService::SetOptions(EmbeddingSearchOptions options) {
    std::lock_guard lock(mutex_);
    options_ = std::move(options);
}

EmbeddingSearchOptions EmbeddingSearchService::options() const {
    std::lock_guard lock(mutex_);
    return options_;
}

bool EmbeddingSearchService::HasIndexedContent() const {
    return index_.size() != 0;
}

std::size_t EmbeddingSearchService::indexed_files() const {
    return index_.file_count();
}

std::size_t EmbeddingSearchService::indexed_chunks() const {
    return index_.size();
}

bool EmbeddingSearchService::ActiveProviderSupportsEmbedding() const {
    const AiProvider* provider = ai_.Active();
    return provider != nullptr && provider->Supports(AiCapability::Embedding);
}

spot_status EmbeddingSearchService::Sync(const std::vector<ContentFile>& files, const interop::CancelSource& cancel,
                                         EmbeddingIndexStats* stats_out) {
    EmbeddingIndexStats stats;
    EmbeddingSearchOptions options = this->options();
    if (!enabled_.load() || options.authorized_directories.empty()) {
        if (stats_out != nullptr) {
            *stats_out = stats;
        }
        return SPOT_ERR_UNSUPPORTED;
    }
    if (!ActiveProviderSupportsEmbedding()) {
        if (stats_out != nullptr) {
            *stats_out = stats;
        }
        return SPOT_ERR_UNSUPPORTED;
    }
    if (files.empty()) {
        if (stats_out != nullptr) {
            *stats_out = stats;
        }
        return SPOT_OK;
    }
    if (options.max_chunks_per_file == 0) {
        options.max_chunks_per_file = kContentMaxChunks;
    }
    if (options.embed_batch == 0) {
        options.embed_batch = 8;
    }

    std::unordered_set<std::uint64_t> eligible;
    eligible.reserve(files.size());
    spot_status first_error = SPOT_OK;
    bool changed = false;
    const auto finish_cancelled = [&]() {
        if (changed) {
            (void)index_.Save(vector_file_);
        }
        if (stats_out != nullptr) {
            *stats_out = stats;
        }
        return SPOT_ERR_CANCELLED;
    };

    for (const ContentFile& file : files) {
        if (cancel.cancelled()) {
            return finish_cancelled();
        }
        if (file.id == 0 || !IsAuthorizedContentPath(file.path, options.authorized_directories)) {
            continue;
        }
        const std::filesystem::path native = spot::platform::FromUtf8(file.path);
        std::error_code error;
        const std::uint64_t size_bytes = std::filesystem::file_size(native, error);
        if (error) {
            continue;
        }
        const auto modified = std::filesystem::last_write_time(native, error);
        if (error) {
            continue;
        }
        const std::uint64_t mtime_ticks = static_cast<std::uint64_t>(modified.time_since_epoch().count());

        if (index_.HasMatchingRecord(file.id, mtime_ticks, size_bytes, file.path, options.model)) {
            eligible.insert(file.id);
            ++stats.skipped_files;
            continue;
        }

        ExtractedContent content;
        const spot_status extracted = ExtractContent(native, content);
        if (extracted != SPOT_OK || content.text.empty()) {
            ++stats.skipped_files;
            continue;
        }
        std::vector<std::string> chunks = ChunkContent(content.text);
        if (chunks.empty()) {
            ++stats.skipped_files;
            continue;
        }
        if (chunks.size() > options.max_chunks_per_file) {
            chunks.resize(options.max_chunks_per_file);
        }
        eligible.insert(file.id);

        const std::string hash = ContentHash(content.text);
        std::vector<VectorRecord> records;
        bool embed_ok = true;
        std::uint32_t chunk_index = 0;
        for (std::size_t offset = 0; offset < chunks.size(); offset += options.embed_batch) {
            if (cancel.cancelled()) {
                return finish_cancelled();
            }
            AiEmbeddingRequest request;
            request.model = options.model;
            request.timeout = options.timeout;
            const std::size_t end = std::min(chunks.size(), offset + options.embed_batch);
            request.inputs.assign(chunks.begin() + static_cast<std::ptrdiff_t>(offset),
                                  chunks.begin() + static_cast<std::ptrdiff_t>(end));
            const AiEmbeddingResult result = ai_.Embed(request, cancel);
            if (result.status == SPOT_ERR_CANCELLED) {
                return finish_cancelled();
            }
            if (result.status != SPOT_OK) {
                SPOT_LOG_WARN("content embedding failed for %s: %s", file.path.c_str(),
                              spot_status_name(result.status));
                if (first_error == SPOT_OK) {
                    first_error = result.status;
                }
                embed_ok = false;
                break;
            }
            if (!ValidVectors(result, request.inputs.size())) {
                if (first_error == SPOT_OK) {
                    first_error = SPOT_ERR_PARSE;
                }
                embed_ok = false;
                break;
            }
            for (std::size_t i = 0; i < result.vectors.size(); ++i) {
                VectorRecord record;
                record.file_id = file.id;
                record.chunk = chunk_index++;
                record.mtime_ticks = mtime_ticks;
                record.size_bytes = size_bytes;
                record.path = file.path;
                record.content_hash = hash;
                record.model = options.model;
                record.values = result.vectors[i];
                records.push_back(std::move(record));
            }
        }
        if (!embed_ok) {
            ++stats.failed_files;
            continue;
        }
        stats.indexed_chunks += records.size();
        ++stats.indexed_files;
        index_.UpsertFile(file.id, std::move(records));
        changed = true;
    }

    if (cancel.cancelled()) {
        return finish_cancelled();
    }
    const std::size_t removed = index_.RetainFiles(eligible);
    stats.removed_vectors = removed;
    changed = changed || removed != 0;
    if (changed) {
        const spot_status saved = index_.Save(vector_file_);
        if (saved != SPOT_OK && first_error == SPOT_OK) {
            first_error = saved;
        }
    }
    if (stats_out != nullptr) {
        *stats_out = stats;
    }
    return first_error;
}

spot_status EmbeddingSearchService::Search(std::string_view query, std::size_t limit,
                                           const interop::CancelSource& cancel, std::vector<SearchItem>& out) {
    out.clear();
    if (!enabled_.load() || query.empty() || limit == 0) {
        return SPOT_ERR_UNSUPPORTED;
    }
    const EmbeddingSearchOptions options = this->options();
    if (options.authorized_directories.empty()) {
        return SPOT_ERR_UNSUPPORTED;
    }
    /* 没有可用向量时直接返回，不发出查询 Embedding 请求。 */
    if (index_.size() == 0 || !index_.HasModel(options.model)) {
        return SPOT_OK;
    }
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }
    if (!ActiveProviderSupportsEmbedding()) {
        return SPOT_OK;
    }

    AiEmbeddingRequest request;
    request.model = options.model;
    request.timeout = options.timeout;
    request.inputs.emplace_back(query);
    const AiEmbeddingResult result = ai_.Embed(request, cancel);
    if (result.status != SPOT_OK) {
        return result.status;
    }
    if (!ValidVectors(result, 1) || result.vectors.front().empty()) {
        return SPOT_ERR_PARSE;
    }

    const std::size_t result_limit = std::min(limit, options.max_results);
    const std::size_t candidate_limit = std::min<std::size_t>(result_limit * 4 + 4, 256);
    const std::vector<VectorMatch> matches =
        index_.Search(result.vectors.front(), options.model, candidate_limit, cancel);
    if (cancel.cancelled()) {
        return SPOT_ERR_CANCELLED;
    }

    std::size_t rank = 0;
    for (const VectorMatch& match : matches) {
        if (rank >= result_limit) {
            break;
        }
        if (match.score < options.min_score) {
            continue;
        }
        SearchItem item;
        item.id = match.file_id;
        item.kind = SPOT_ITEM_FILE;
        item.source = SPOT_SOURCE_DEEP;
        item.match = SPOT_MATCH_NONE;
        const float normalized = std::clamp(match.score, 0.0f, 1.0f);
        item.score = std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::lround(normalized * 1000.0f)));
        item.title = FileNameOf(match.path);
        item.subtitle = ParentOf(match.path);
        item.target = match.path;
        out.push_back(std::move(item));
        ++rank;
    }
    return SPOT_OK;
}

} // namespace spot::services
