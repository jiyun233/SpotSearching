#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"

/*
 * F25 本地向量存储：元数据 + 浮点向量的最小闭环，不引入 ANN 依赖。
 *
 * 文件格式（小端，版本 1）：
 *   magic "SPOTVEC1" | u32 version | u32 record_count
 *   每条记录：u64 file_id | u32 chunk | u64 mtime_ticks | u64 size_bytes
 *             | string path | string content_hash | string model
 *             | u32 dim | f32[dim] values
 * 字符串为 u32 长度 + UTF-8 字节。
 *
 * 一个文件可对应多个分块向量；检索时按余弦相似度排序并在同一 file_id 内保留最高分。
 */
namespace spot::services {

struct VectorRecord {
    std::uint64_t file_id = 0;
    std::uint32_t chunk = 0;
    std::uint64_t mtime_ticks = 0;
    std::uint64_t size_bytes = 0;
    std::string path;
    std::string content_hash;
    std::string model;
    std::vector<float> values;
};

struct VectorMatch {
    std::uint64_t file_id = 0;
    std::uint32_t chunk = 0;
    float score = 0.0f;
    std::string path;
};

class VectorIndex final {
  public:
    /* 文件不存在返回 SPOT_ERR_NOT_FOUND（保持原索引不变）；损坏返回 SPOT_ERR_PARSE。 */
    spot_status Load(const std::filesystem::path& path);
    spot_status Save(const std::filesystem::path& path) const;

    void Clear();
    void UpsertFile(std::uint64_t file_id, std::vector<VectorRecord> records);
    bool RemoveFile(std::uint64_t file_id);
    /* 只保留仍被文件索引覆盖的 file_id，返回移除的向量条数。 */
    std::size_t RetainFiles(const std::unordered_set<std::uint64_t>& keep);
    bool HasModel(std::string_view model) const;
    bool HasMatchingRecord(std::uint64_t file_id, std::uint64_t mtime_ticks, std::uint64_t size_bytes,
                           std::string_view path, std::string_view model) const;
    std::size_t size() const;
    std::size_t file_count() const;
    std::vector<VectorRecord> Records() const;

    /* 余弦相似度检索：维度或模型不一致的记录直接忽略，每文件只返回最高分。 */
    std::vector<VectorMatch> Search(const std::vector<float>& query, std::string_view model, std::size_t limit,
                                    const interop::CancelSource& cancel) const;

  private:
    mutable std::mutex mutex_;
    std::vector<VectorRecord> records_;
};

} // namespace spot::services
