#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"
#include "spot/services/ai_provider.h"
#include "spot/services/ai_service.h"
#include "spot/services/app_discovery.h"
#include "spot/services/file_index_service.h"
#include "spot/services/search_coordinator.h"

/*
 * 大模型语义搜索。
 *
 * 流程：本地预筛候选（文件索引 + 已安装应用）→ 作为上下文交给外部 LLM →
 * 模型返回候选编号列表 → 映射回可展示的搜索结果。
 *
 * 约束（boundaries.md 第 9 节）：
 *   - 默认关闭；未开启或未授权上传时 Search 立即返回 SPOT_ERR_UNSUPPORTED，不发任何请求；
 *   - 只发送元数据（文件名、路径、应用名），不发送文件内容；
 *   - 模型返回的编号一律校验，越界、重复与不存在的编号直接丢弃；
 *   - 失败与取消不影响普通搜索的结果集合。
 */
namespace spot::services {

struct SemanticOptions {
    std::size_t max_candidates = 200; /* 本地预筛候选上限 */
    std::size_t max_results = 20;
    bool include_apps = true;
    std::chrono::milliseconds timeout{30000};
    /* 只有以该前缀开头的查询才会请求外部模型；为空表示不过滤。
     * 前缀为 "?" 时同时接受中文输入法常见的全角「？」。 */
    std::string trigger_prefix = "?";
};

/* 上下文里的一条候选；label 是提示词中使用的 1 起始编号。 */
struct SemanticCandidate {
    std::uint32_t label = 0;
    std::uint64_t id = 0;
    spot_item_kind kind = SPOT_ITEM_UNKNOWN;
    std::uint32_t score = 0;
    std::string name;
    std::string path;
};

struct SemanticContext {
    std::string query;
    std::vector<SemanticCandidate> candidates;
};

/* 模型回复中的一条命中；candidate 为空表示无效。 */
struct SemanticMatch {
    std::size_t candidate = 0;
    std::string reason;
};

/* 把文件候选与应用列表转成上下文：文件在前，应用在后，编号连续。 */
SemanticContext BuildSemanticContext(std::string_view query, const std::vector<FileCandidate>& files,
                                     const std::vector<DiscoveredApp>& apps, bool include_apps);

/* 生成 system + user 两条消息；上下文为空时返回空列表。 */
std::vector<AiMessage> BuildSemanticMessages(const SemanticContext& context, const SemanticOptions& options);

/*
 * 解析模型回复。容忍 ```json 代码块与前后解释文字；只接受上下文里存在的编号，
 * 重复编号只保留第一次出现。回复中没有任何合法编号时返回 SPOT_ERR_PARSE。
 */
spot_status ParseSemanticReply(std::string_view text, const SemanticContext& context, std::size_t max_results,
                               std::vector<SemanticMatch>& out);

/* 把命中映射成搜索结果；按模型给出的顺序排列。 */
void MapSemanticMatches(const SemanticContext& context, const std::vector<SemanticMatch>& matches,
                        std::vector<SearchItem>& out);

class SemanticSearchService final : public DeepSearchSource {
  public:
    /* 收集上下文的回调：在 worker 线程执行，必须周期性检查 cancel。 */
    using ContextProvider = std::function<spot_status(std::string_view query, std::size_t max_candidates,
                                                      const interop::CancelSource& cancel, SemanticContext& out)>;

    SemanticSearchService(AiService& ai, ContextProvider provider, SemanticOptions options);

    std::string_view Name() const noexcept override {
        return "llm_semantic";
    }

    /* 未授权上传时返回 SPOT_ERR_UNSUPPORTED；本类不自行读取配置。 */
    void SetEnabled(bool enabled) noexcept;
    bool enabled() const noexcept;

    spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                       std::vector<SearchItem>& out) override;

  private:
    AiService& ai_;
    ContextProvider provider_;
    SemanticOptions options_;
    std::atomic<bool> enabled_{false};
};

} // namespace spot::services
