#include "spot/services/vector_index.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <utility>

namespace spot::services {
namespace {

constexpr char kMagic[8] = {'S', 'P', 'O', 'T', 'V', 'E', 'C', '1'};
constexpr std::uint32_t kFormatVersion = 1;
constexpr std::uint32_t kMaxDimension = 8192;
constexpr std::uint32_t kMaxStringLength = 1u << 20;
constexpr std::uint32_t kMaxRecords = 1'000'000;

template <typename T> void AppendPod(std::vector<unsigned char>& buffer, const T& value) {
    constexpr auto size = sizeof(T);
    const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
    buffer.insert(buffer.end(), bytes, bytes + size);
}

template <typename T> bool ReadPod(const std::vector<unsigned char>& buffer, std::size_t& offset, T& out) {
    if (buffer.size() - offset < sizeof(T)) {
        return false;
    }
    std::memcpy(&out, buffer.data() + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

void AppendString(std::vector<unsigned char>& buffer, std::string_view text) {
    AppendPod<std::uint32_t>(buffer, static_cast<std::uint32_t>(text.size()));
    buffer.insert(buffer.end(), text.begin(), text.end());
}

bool ReadString(const std::vector<unsigned char>& buffer, std::size_t& offset, std::string& out) {
    std::uint32_t length = 0;
    if (!ReadPod(buffer, offset, length) || length > kMaxStringLength || buffer.size() - offset < length) {
        return false;
    }
    out.assign(reinterpret_cast<const char*>(buffer.data() + offset), length);
    offset += length;
    return true;
}

bool ReadFileBytes(const std::filesystem::path& path, std::vector<unsigned char>& out) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        return false;
    }
    const std::streamoff size = stream.tellg();
    if (size < 0) {
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    stream.seekg(0, std::ios::beg);
    if (!out.empty()) {
        stream.read(reinterpret_cast<char*>(out.data()), size);
        if (!stream) {
            return false;
        }
    }
    return true;
}

bool WriteFileAtomically(const std::filesystem::path& path, const std::vector<unsigned char>& bytes) {
    std::error_code error;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            return false;
        }
    }
    auto temporary = path;
    temporary += L".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            return false;
        }
        if (!bytes.empty()) {
            stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        stream.flush();
        if (!stream) {
            stream.close();
            std::filesystem::remove(temporary, error);
            return false;
        }
    }
    if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

bool ValidRecord(const VectorRecord& record) {
    return !record.values.empty() && record.values.size() <= kMaxDimension && !record.model.empty() &&
           std::all_of(record.values.begin(), record.values.end(), [](float value) { return std::isfinite(value); });
}

} // namespace

void VectorIndex::Clear() {
    std::lock_guard lock(mutex_);
    records_.clear();
}

void VectorIndex::UpsertFile(std::uint64_t file_id, std::vector<VectorRecord> records) {
    std::lock_guard lock(mutex_);
    std::erase_if(records_, [file_id](const VectorRecord& record) { return record.file_id == file_id; });
    records_.reserve(records_.size() + records.size());
    for (VectorRecord& record : records) {
        if (record.file_id == file_id && ValidRecord(record)) {
            records_.push_back(std::move(record));
        }
    }
}

bool VectorIndex::RemoveFile(std::uint64_t file_id) {
    std::lock_guard lock(mutex_);
    const auto old_size = records_.size();
    std::erase_if(records_, [file_id](const VectorRecord& record) { return record.file_id == file_id; });
    return records_.size() != old_size;
}

std::size_t VectorIndex::RetainFiles(const std::unordered_set<std::uint64_t>& keep) {
    std::lock_guard lock(mutex_);
    const auto old_size = records_.size();
    std::erase_if(records_, [&keep](const VectorRecord& record) { return !keep.contains(record.file_id); });
    return old_size - records_.size();
}

bool VectorIndex::HasModel(std::string_view model) const {
    std::lock_guard lock(mutex_);
    return std::any_of(records_.begin(), records_.end(),
                       [model](const VectorRecord& record) { return record.model == model; });
}

bool VectorIndex::HasMatchingRecord(std::uint64_t file_id, std::uint64_t mtime_ticks, std::uint64_t size_bytes,
                                    std::string_view path, std::string_view model) const {
    std::lock_guard lock(mutex_);
    return std::any_of(records_.begin(), records_.end(), [&](const VectorRecord& record) {
        return record.file_id == file_id && record.mtime_ticks == mtime_ticks && record.size_bytes == size_bytes &&
               record.path == path && record.model == model;
    });
}

std::size_t VectorIndex::size() const {
    std::lock_guard lock(mutex_);
    return records_.size();
}

std::size_t VectorIndex::file_count() const {
    std::lock_guard lock(mutex_);
    std::unordered_set<std::uint64_t> ids;
    ids.reserve(records_.size());
    for (const VectorRecord& record : records_) {
        ids.insert(record.file_id);
    }
    return ids.size();
}

std::vector<VectorRecord> VectorIndex::Records() const {
    std::lock_guard lock(mutex_);
    return records_;
}

spot_status VectorIndex::Load(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        return SPOT_ERR_NOT_FOUND;
    }
    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(path, bytes)) {
        return SPOT_ERR_IO;
    }
    if (bytes.size() < sizeof(kMagic) + sizeof(std::uint32_t) * 2 ||
        std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0) {
        return SPOT_ERR_PARSE;
    }
    std::size_t offset = sizeof(kMagic);
    std::uint32_t version = 0;
    std::uint32_t count = 0;
    if (!ReadPod(bytes, offset, version) || version != kFormatVersion || !ReadPod(bytes, offset, count) ||
        count > kMaxRecords) {
        return SPOT_ERR_PARSE;
    }

    std::vector<VectorRecord> parsed;
    parsed.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        VectorRecord record;
        std::uint32_t dimension = 0;
        if (!ReadPod(bytes, offset, record.file_id) || !ReadPod(bytes, offset, record.chunk) ||
            !ReadPod(bytes, offset, record.mtime_ticks) || !ReadPod(bytes, offset, record.size_bytes) ||
            !ReadString(bytes, offset, record.path) || !ReadString(bytes, offset, record.content_hash) ||
            !ReadString(bytes, offset, record.model) || !ReadPod(bytes, offset, dimension) || dimension == 0 ||
            dimension > kMaxDimension || bytes.size() - offset < static_cast<std::size_t>(dimension) * sizeof(float)) {
            return SPOT_ERR_PARSE;
        }
        record.values.resize(dimension);
        for (std::uint32_t d = 0; d < dimension; ++d) {
            std::uint32_t bits = 0;
            if (!ReadPod(bytes, offset, bits)) {
                return SPOT_ERR_PARSE;
            }
            std::memcpy(&record.values[d], &bits, sizeof(float));
        }
        if (!ValidRecord(record)) {
            return SPOT_ERR_PARSE;
        }
        parsed.push_back(std::move(record));
    }
    if (offset != bytes.size()) {
        return SPOT_ERR_PARSE;
    }

    std::lock_guard lock(mutex_);
    records_ = std::move(parsed);
    return SPOT_OK;
}

spot_status VectorIndex::Save(const std::filesystem::path& path) const {
    if (path.empty()) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    std::vector<VectorRecord> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = records_;
    }
    if (snapshot.size() > kMaxRecords) {
        return SPOT_ERR_IO;
    }

    std::vector<unsigned char> bytes;
    bytes.reserve(sizeof(kMagic) + sizeof(std::uint32_t) * 2 + snapshot.size() * 64);
    bytes.insert(bytes.end(), kMagic, kMagic + sizeof(kMagic));
    AppendPod<std::uint32_t>(bytes, kFormatVersion);
    AppendPod<std::uint32_t>(bytes, static_cast<std::uint32_t>(snapshot.size()));
    for (const VectorRecord& record : snapshot) {
        AppendPod(bytes, record.file_id);
        AppendPod(bytes, record.chunk);
        AppendPod(bytes, record.mtime_ticks);
        AppendPod(bytes, record.size_bytes);
        AppendString(bytes, record.path);
        AppendString(bytes, record.content_hash);
        AppendString(bytes, record.model);
        AppendPod<std::uint32_t>(bytes, static_cast<std::uint32_t>(record.values.size()));
        for (const float value : record.values) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(float));
            AppendPod(bytes, bits);
        }
    }
    return WriteFileAtomically(path, bytes) ? SPOT_OK : SPOT_ERR_IO;
}

std::vector<VectorMatch> VectorIndex::Search(const std::vector<float>& query, std::string_view model, std::size_t limit,
                                             const interop::CancelSource& cancel) const {
    std::vector<VectorMatch> matches;
    if (limit == 0 || query.empty()) {
        return matches;
    }

    std::lock_guard lock(mutex_);
    double query_norm = 0.0;
    for (const float value : query) {
        query_norm += static_cast<double>(value) * static_cast<double>(value);
    }
    if (query_norm <= 0.0) {
        return matches;
    }
    query_norm = std::sqrt(query_norm);

    std::unordered_map<std::uint64_t, VectorMatch> best;
    for (const VectorRecord& record : records_) {
        if (cancel.cancelled()) {
            return {};
        }
        if (record.model != model || record.values.size() != query.size()) {
            continue;
        }
        double dot = 0.0;
        double norm = 0.0;
        for (std::size_t i = 0; i < query.size(); ++i) {
            dot += static_cast<double>(query[i]) * static_cast<double>(record.values[i]);
            norm += static_cast<double>(record.values[i]) * static_cast<double>(record.values[i]);
        }
        if (norm <= 0.0) {
            continue;
        }
        float score = static_cast<float>(dot / (query_norm * std::sqrt(norm)));
        score = std::clamp(score, -1.0f, 1.0f);
        const auto it = best.find(record.file_id);
        if (it == best.end()) {
            best.emplace(
                record.file_id,
                VectorMatch{.file_id = record.file_id, .chunk = record.chunk, .score = score, .path = record.path});
        } else if (score > it->second.score) {
            it->second =
                VectorMatch{.file_id = record.file_id, .chunk = record.chunk, .score = score, .path = record.path};
        }
    }

    matches.reserve(best.size());
    for (const auto& [id, match] : best) {
        (void)id;
        matches.push_back(match);
    }
    std::sort(matches.begin(), matches.end(), [](const VectorMatch& left, const VectorMatch& right) {
        if (left.score != right.score) {
            return left.score > right.score;
        }
        return left.file_id < right.file_id;
    });
    if (matches.size() > limit) {
        matches.resize(limit);
    }
    return matches;
}

} // namespace spot::services
