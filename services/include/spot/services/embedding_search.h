#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"
#include "spot/services/ai_service.h"
#include "spot/services/content_extractor.h"
#include "spot/services/search_coordinator.h"
#include "spot/services/vector_index.h"

/*
 * F25 文件内容向量索引 + 向量语义搜索。
 *
 * 安全边界：
 *   - 总开关默认关闭；关闭、未配置授权目录、活动 Provider 不支持 Embedding、
 *     或没有可检索向量时，索引与查询都不会发出任何请求；
 *   - 只有显式加入 authorized_directories 的目录下的文本内容才会被读取并
 *     发送给 Embedding 接口；该目录列表本身就是逐目录上传授权；
 *   - 内容向量只保存向量与元数据（路径、修改时间、大小、内容哈希），不保存原文。
 */
namespace spot::services {

struct ContentFile {
    std::uint64_t id = 0;
    std::string path;
};

struct EmbeddingSearchOptions {
    std::string model = "text-embedding-3-small";
    std::vector<std::string> authorized_directories;
    std::size_t max_results = 20;
    std::size_t max_chunks_per_file = kContentMaxChunks;
    std::size_t embed_batch = 8;
    float min_score = 0.25f;
    std::chrono::milliseconds timeout{30000};
};

struct EmbeddingIndexStats {
    std::size_t indexed_files = 0;
    std::size_t skipped_files = 0;
    std::size_t failed_files = 0;
    std::size_t indexed_chunks = 0;
    std::size_t removed_vectors = 0;
};

class EmbeddingSearchService final : public DeepSearchSource {
  public:
    EmbeddingSearchService(AiService& ai, std::filesystem::path vector_file, EmbeddingSearchOptions options);

    std::string_view Name() const noexcept override {
        return "embedding_search";
    }

    /* 向量文件缺失视为空索引；损坏返回 SPOT_ERR_PARSE。 */
    spot_status Load();
    spot_status Save() const;

    void SetEnabled(bool enabled) noexcept;
    bool enabled() const noexcept;
    void SetOptions(EmbeddingSearchOptions options);
    EmbeddingSearchOptions options() const;

    /*
     * 同步给定文件集合的向量：只处理授权目录内、可提取且内容有变化的文本文件；
     * 未授权或已从集合移除的文件对应向量会被清理。files 为空时不改动现有索引。
     */
    spot_status Sync(const std::vector<ContentFile>& files, const interop::CancelSource& cancel,
                     EmbeddingIndexStats* stats = nullptr);

    /* 启用且存在匹配模型的向量时才发送查询 Embedding 请求。 */
    spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                       std::vector<SearchItem>& out) override;

    bool HasIndexedContent() const;
    std::size_t indexed_files() const;
    std::size_t indexed_chunks() const;

  private:
    bool ActiveProviderSupportsEmbedding() const;

    AiService& ai_;
    std::filesystem::path vector_file_;
    mutable std::mutex mutex_;
    EmbeddingSearchOptions options_;
    VectorIndex index_;
    std::atomic<bool> enabled_{false};
};

} // namespace spot::services
