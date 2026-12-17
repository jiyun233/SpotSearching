#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "spot/common/status.h"
#include "spot/core/interop.hpp"
#include "spot/platform/http_client.h"
#include "spot/services/ai_provider.h"
#include "spot/services/ai_service.h"
#include "spot/services/search_coordinator.h"

/*
 * F26 Web Search 接入。
 *
 * - 网络搜索默认关闭；未启用或查询为空时 `WebSearchService::Search` 很快返回且
 *   不调用 HTTP 或 AI Provider；启用后结果明确标记 `SPOT_SOURCE_WEB` 与站点名。
 * - 搜索源抽象：`WebSearchProvider` 负责取回结果，默认实现为 Bing RSS（无需密钥）；
 *   业务层不感知 HTML/XML 解析细节。
 * - 每条结果保留标题、站点名、摘要片段与来源链接（`SearchItem::target`）；
 *   AI 摘要依赖 F23 的 Chat 能力，不可用或失败时只返回标题、站点与链接。
 */
namespace spot::services {

inline constexpr std::string_view kDefaultBingRssEndpoint = "https://www.bing.com/search?format=rss&q=";

struct WebSearchOptions {
    std::size_t max_results = 5;
    std::chrono::milliseconds timeout{6000};
};

struct WebSearchResult {
    std::string title;
    std::string url;
    std::string site;
    std::string snippet;
};

class WebSearchProvider {
  public:
    virtual ~WebSearchProvider() = default;
    virtual std::string_view Name() const noexcept = 0;
    virtual spot_status Search(std::string_view query, const WebSearchOptions& options,
                               const interop::CancelSource& cancel, std::vector<WebSearchResult>& out) = 0;
};

/* 纯函数：UTF-8 查询参数编码，非保留字符保持原样；空格编码为 %20。 */
std::string UrlEncodeWebQuery(std::string_view query);

/* 从 http/https URL 提取站点名（主机名去掉前导 www.，小写）；非法返回空串。 */
std::string SiteNameFromUrl(std::string_view url);

/* 解析 Bing RSS XML；非法响应返回 SPOT_ERR_PARSE，取消返回 SPOT_ERR_CANCELLED。 */
spot_status ParseBingRssResults(std::string_view xml, std::size_t limit, const interop::CancelSource& cancel,
                                std::vector<WebSearchResult>& out);

class BingRssWebSearchProvider final : public WebSearchProvider {
  public:
    explicit BingRssWebSearchProvider(std::shared_ptr<platform::HttpClient> http,
                                      std::string endpoint = std::string{kDefaultBingRssEndpoint});

    std::string_view Name() const noexcept override {
        return "bing_rss";
    }

    spot_status Search(std::string_view query, const WebSearchOptions& options, const interop::CancelSource& cancel,
                       std::vector<WebSearchResult>& out) override;

  private:
    std::shared_ptr<platform::HttpClient> http_;
    std::string endpoint_;
};

/* ------------------------------------------------------------------ 摘要 */

/* 生成 system + user 两条消息；结果为空时返回空列表。 */
std::vector<AiMessage> BuildWebSummaryMessages(std::string_view query, const std::vector<WebSearchResult>& results);

/*
 * 解析模型摘要回复：容忍代码块与解释文字，只接受 1..result_count 的编号，
 * 重复编号保留第一次出现；没有任何可用摘要时返回 SPOT_ERR_PARSE。
 */
spot_status ParseWebSummaryReply(std::string_view reply, std::size_t result_count, std::vector<std::string>& out);

/* 结果映射：title / target=链接 / subtitle=站点名[ · 摘要]，来源固定为 SPOT_SOURCE_WEB。 */
SearchItem MakeWebSearchItem(const WebSearchResult& result, std::string_view summary, std::size_t rank);

/*
 * 明确由本地工具/插件处理的命令式查询（`=`、全角 `＝`、`calc`）。
 * 网络搜索不为这类查询发出任何请求。
 */
bool IsLocalCommandQuery(std::string_view query);

/* ------------------------------------------------------------------ 服务 */

class WebSearchService final : public DeepSearchSource {
  public:
    WebSearchService(std::shared_ptr<WebSearchProvider> provider, AiService* ai, WebSearchOptions options);

    std::string_view Name() const noexcept override {
        return "web_search";
    }

    void SetEnabled(bool enabled) noexcept {
        enabled_.store(enabled);
    }
    bool enabled() const noexcept {
        return enabled_.load();
    }
    void SetSummaryEnabled(bool enabled) noexcept {
        summary_enabled_.store(enabled);
    }
    bool summary_enabled() const noexcept {
        return summary_enabled_.load();
    }

    spot_status Search(std::string_view query, std::size_t limit, const interop::CancelSource& cancel,
                       std::vector<SearchItem>& out) override;

  private:
    std::shared_ptr<WebSearchProvider> provider_;
    AiService* ai_ = nullptr;
    WebSearchOptions options_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> summary_enabled_{true};
};

} // namespace spot::services
