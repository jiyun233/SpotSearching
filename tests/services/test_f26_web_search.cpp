#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "spot/platform/http_client.h"
#include "spot/services/ai_provider.h"
#include "spot/services/ai_service.h"
#include "spot/services/search_coordinator.h"
#include "spot/services/web_search.h"
#include "spot/ui/launcher_view_model.h"

namespace {

using spot::interop::CancelSource;
using spot::platform::HttpClient;
using spot::platform::HttpRequest;
using spot::platform::HttpResponse;
using spot::services::AiCapability;
using spot::services::AiChatRequest;
using spot::services::AiChatResult;
using spot::services::AiProvider;
using spot::services::AiService;
using spot::services::SearchItem;
using spot::services::WebSearchOptions;
using spot::services::WebSearchProvider;
using spot::services::WebSearchResult;
using spot::services::WebSearchService;

class FakeHttpClient final : public HttpClient {
  public:
    HttpResponse Send(const HttpRequest& request, const CancelSource* cancel) override {
        requests.push_back(request);
        if (cancel != nullptr && cancel->cancelled()) {
            return HttpResponse{.status = SPOT_ERR_CANCELLED, .http_status = 0, .body = {}};
        }
        return response;
    }

    std::vector<HttpRequest> requests;
    HttpResponse response{.status = SPOT_OK, .http_status = 200, .body = {}};
};

struct ProviderState {
    int calls = 0;
    spot_status status = SPOT_OK;
    std::vector<WebSearchResult> results;
    std::size_t seen_limit = 0;
};

class FakeWebSearchProvider final : public WebSearchProvider {
  public:
    explicit FakeWebSearchProvider(std::shared_ptr<ProviderState> state) : state_(std::move(state)) {}

    std::string_view Name() const noexcept override {
        return "fake_web";
    }

    spot_status Search(std::string_view query, const WebSearchOptions& options, const CancelSource& cancel,
                       std::vector<WebSearchResult>& out) override {
        (void)query;
        ++state_->calls;
        state_->seen_limit = options.max_results;
        out.clear();
        if (cancel.cancelled()) {
            return SPOT_ERR_CANCELLED;
        }
        if (state_->status != SPOT_OK) {
            return state_->status;
        }
        for (const WebSearchResult& result : state_->results) {
            if (out.size() >= options.max_results) {
                break;
            }
            out.push_back(result);
        }
        return SPOT_OK;
    }

  private:
    std::shared_ptr<ProviderState> state_;
};

struct ChatState {
    int calls = 0;
    spot_status status = SPOT_OK;
    std::string reply;
    std::vector<AiChatRequest> requests;
};

class FakeChatProvider final : public AiProvider {
  public:
    FakeChatProvider(std::shared_ptr<ChatState> state, bool supports_chat)
        : state_(std::move(state)), supports_chat_(supports_chat) {}

    std::string_view Id() const noexcept override {
        return "fake_chat";
    }

    std::uint32_t Capabilities() const noexcept override {
        return supports_chat_ ? spot::services::ToMask(AiCapability::Chat)
                              : spot::services::ToMask(AiCapability::Embedding);
    }

    AiChatResult Chat(const AiChatRequest& request, const CancelSource& cancel) override {
        ++state_->calls;
        state_->requests.push_back(request);
        AiChatResult result;
        if (cancel.cancelled()) {
            result.status = SPOT_ERR_CANCELLED;
            return result;
        }
        result.status = state_->status;
        if (result.status == SPOT_OK) {
            result.text = state_->reply;
        }
        return result;
    }

  private:
    std::shared_ptr<ChatState> state_;
    bool supports_chat_;
};

std::vector<WebSearchResult> SampleResults() {
    return {
        WebSearchResult{.title = "Apple Pie Recipe",
                        .url = "https://www.example.com/apple-pie",
                        .site = "example.com",
                        .snippet = "A classic apple pie recipe with cinnamon."},
        WebSearchResult{.title = "Apple Inc.",
                        .url = "https://news.example.org/apple",
                        .site = "news.example.org",
                        .snippet = "Latest news about Apple."},
    };
}

std::string SampleRss() {
    return R"XML(<?xml version="1.0" encoding="UTF-8"?>
<rss version="2.0"><channel><title>Bing</title>
<item>
  <title>Apple &amp; Pie</title>
  <link>https://www.example.com/apple?x=1&amp;y=2</link>
  <description><![CDATA[Hello <b>world</b> &amp; more]]></description>
</item>
<item>
  <title>Duplicate</title>
  <link>HTTPS://WWW.EXAMPLE.COM/apple?x=1&amp;y=2</link>
  <description>dup</description>
</item>
<item>
  <title>Bad</title>
  <link>javascript:alert(1)</link>
  <description>bad</description>
</item>
<item>
  <link>https://other.org/path</link>
  <description>Other &lt;b&gt;site&lt;/b&gt;</description>
</item>
</channel></rss>)XML";
}

/* ------------------------------------------------------------------ 编码与解析 */

TEST(F26Test, EncodesQueriesAndExtractsSiteNames) {
    EXPECT_EQ(spot::services::UrlEncodeWebQuery("a b&c/你"), "a%20b%26c%2F%E4%BD%A0");
    EXPECT_EQ(spot::services::UrlEncodeWebQuery("AbC-._~"), "AbC-._~");
    EXPECT_EQ(spot::services::SiteNameFromUrl("https://www.Example.com:8080/x?y=1#z"), "example.com");
    EXPECT_EQ(spot::services::SiteNameFromUrl("http://sub.example.co.uk/"), "sub.example.co.uk");
    EXPECT_EQ(spot::services::SiteNameFromUrl("https://user@www.site.test:443/a"), "site.test");
    EXPECT_TRUE(spot::services::SiteNameFromUrl("ftp://example.com").empty());
    EXPECT_TRUE(spot::services::SiteNameFromUrl("not a url").empty());
    EXPECT_TRUE(spot::services::SiteNameFromUrl("https://exa mple.com").empty());
}

TEST(F26Test, ParsesBingRssWithEntitiesCdataAndDedupe) {
    const CancelSource cancel;
    std::vector<WebSearchResult> out;
    ASSERT_EQ(spot::services::ParseBingRssResults(SampleRss(), 5, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 2u);

    EXPECT_EQ(out[0].title, "Apple & Pie");
    EXPECT_EQ(out[0].url, "https://www.example.com/apple?x=1&y=2");
    EXPECT_EQ(out[0].site, "example.com");
    EXPECT_EQ(out[0].snippet, "Hello world & more");

    EXPECT_EQ(out[1].title, "other.org");
    EXPECT_EQ(out[1].url, "https://other.org/path");
    EXPECT_EQ(out[1].site, "other.org");
    EXPECT_EQ(out[1].snippet, "Other site");

    std::vector<WebSearchResult> limited;
    ASSERT_EQ(spot::services::ParseBingRssResults(SampleRss(), 1, cancel, limited), SPOT_OK);
    EXPECT_EQ(limited.size(), 1u);

    EXPECT_EQ(spot::services::ParseBingRssResults("not xml at all", 5, cancel, out), SPOT_ERR_PARSE);
    CancelSource cancelled;
    cancelled.cancel();
    EXPECT_EQ(spot::services::ParseBingRssResults(SampleRss(), 5, cancelled, out), SPOT_ERR_CANCELLED);
    EXPECT_TRUE(out.empty());
}

/* ------------------------------------------------------------------ Provider */

TEST(F26Test, BingProviderBuildsGetRequestAndHandlesErrors) {
    auto http = std::make_shared<FakeHttpClient>();
    http->response.body = SampleRss();
    spot::services::BingRssWebSearchProvider provider(http);

    WebSearchOptions options;
    options.max_results = 2;
    options.timeout = std::chrono::milliseconds{1234};
    const CancelSource cancel;
    std::vector<WebSearchResult> out;
    ASSERT_EQ(provider.Search("hello 世界", options, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 2u);
    ASSERT_EQ(http->requests.size(), 1u);
    EXPECT_EQ(http->requests[0].method, "GET");
    EXPECT_EQ(http->requests[0].url, "https://www.bing.com/search?format=rss&q=hello%20%E4%B8%96%E7%95%8C");
    EXPECT_EQ(http->requests[0].timeout.count(), 1234);
    EXPECT_FALSE(http->requests[0].headers.empty());

    http->response = {.status = SPOT_OK, .http_status = 500, .body = {}};
    EXPECT_EQ(provider.Search("x", options, cancel, out), SPOT_ERR_IO);

    http->response = {.status = SPOT_ERR_IO, .http_status = 0, .body = {}};
    EXPECT_EQ(provider.Search("x", options, cancel, out), SPOT_ERR_IO);

    http->requests.clear();
    CancelSource cancelled;
    cancelled.cancel();
    EXPECT_EQ(provider.Search("x", options, cancelled, out), SPOT_ERR_CANCELLED);
    EXPECT_TRUE(http->requests.empty());
}

/* ------------------------------------------------------------------ 服务 */

TEST(F26Test, DisabledOrBlankServiceMakesNoRequests) {
    auto state = std::make_shared<ProviderState>();
    state->results = SampleResults();
    auto chat = std::make_shared<ChatState>();
    AiService ai;
    ai.Register(std::make_unique<FakeChatProvider>(chat, true));
    WebSearchService service(std::make_shared<FakeWebSearchProvider>(state), &ai, {});
    const CancelSource cancel;
    std::vector<SearchItem> out;

    /* 默认关闭：零请求、零 Chat。 */
    EXPECT_EQ(service.Search("apple", 10, cancel, out), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(state->calls, 0);
    EXPECT_EQ(chat->calls, 0);

    service.SetEnabled(true);
    EXPECT_EQ(service.Search("   ", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());
    EXPECT_EQ(state->calls, 0);
    EXPECT_EQ(chat->calls, 0);
}

TEST(F26Test, LocalCommandQueriesNeverReachTheNetwork) {
    auto state = std::make_shared<ProviderState>();
    state->results = SampleResults();
    auto chat = std::make_shared<ChatState>();
    AiService ai;
    ai.Register(std::make_unique<FakeChatProvider>(chat, true));
    WebSearchService service(std::make_shared<FakeWebSearchProvider>(state), &ai, {});
    service.SetEnabled(true);

    const CancelSource cancel;
    std::vector<SearchItem> out;
    for (const char* query : {"= 12*3+5", "＝ 12*3＋5", "calc 1+2", "CALC\t1+2", "calc　1+2"}) {
        EXPECT_EQ(service.Search(query, 10, cancel, out), SPOT_OK);
        EXPECT_TRUE(out.empty());
    }
    EXPECT_EQ(state->calls, 0);
    EXPECT_EQ(chat->calls, 0);

    EXPECT_TRUE(spot::services::IsLocalCommandQuery("=1"));
    EXPECT_TRUE(spot::services::IsLocalCommandQuery("  ＝1"));
    EXPECT_TRUE(spot::services::IsLocalCommandQuery("calc"));
    EXPECT_FALSE(spot::services::IsLocalCommandQuery("calculate 1+2"));
    EXPECT_FALSE(spot::services::IsLocalCommandQuery("apple"));
}

TEST(F26Test, ReturnsTitleSiteAndLinkWithoutChatCapability) {
    auto state = std::make_shared<ProviderState>();
    state->results = SampleResults();
    auto chat = std::make_shared<ChatState>();
    AiService ai;
    ai.Register(std::make_unique<FakeChatProvider>(chat, false));
    WebSearchService service(std::make_shared<FakeWebSearchProvider>(state), &ai, {});
    service.SetEnabled(true);

    const CancelSource cancel;
    std::vector<SearchItem> out;
    ASSERT_EQ(service.Search("apple", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(chat->calls, 0);
    EXPECT_EQ(state->calls, 1);
    EXPECT_EQ(state->seen_limit, 5u);

    EXPECT_EQ(out[0].kind, SPOT_ITEM_WEB);
    EXPECT_EQ(out[0].source, SPOT_SOURCE_WEB);
    EXPECT_EQ(out[0].title, "Apple Pie Recipe");
    EXPECT_EQ(out[0].target, "https://www.example.com/apple-pie");
    EXPECT_EQ(out[0].subtitle, "example.com");
    EXPECT_GT(out[0].score, out[1].score);
    EXPECT_EQ(out[1].source, SPOT_SOURCE_WEB);
    EXPECT_EQ(out[1].subtitle, "news.example.org");

    /* 无活动 AI Provider 时同样只返回标题、站点与链接。 */
    AiService empty_ai;
    WebSearchService plain(std::make_shared<FakeWebSearchProvider>(state), &empty_ai, {});
    plain.SetEnabled(true);
    ASSERT_EQ(plain.Search("apple", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0].subtitle, "example.com");
}

TEST(F26Test, UsesChatSummaryAndFallsBackOnFailure) {
    auto state = std::make_shared<ProviderState>();
    state->results = SampleResults();
    auto chat = std::make_shared<ChatState>();
    chat->reply = R"([{"n":1,"summary":"苹果派做法"},{"n":2,"summary":"Apple 新闻"}])";
    AiService ai;
    ai.Register(std::make_unique<FakeChatProvider>(chat, true));
    WebSearchService service(std::make_shared<FakeWebSearchProvider>(state), &ai, {});
    service.SetEnabled(true);

    const CancelSource cancel;
    std::vector<SearchItem> out;
    ASSERT_EQ(service.Search("apple", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 2u);
    ASSERT_EQ(chat->calls, 1);
    ASSERT_EQ(chat->requests.size(), 1u);
    ASSERT_EQ(chat->requests[0].messages.size(), 2u);
    EXPECT_NE(chat->requests[0].messages[1].content.find("apple"), std::string::npos);
    EXPECT_NE(chat->requests[0].messages[1].content.find("Apple Pie Recipe"), std::string::npos);
    EXPECT_NE(chat->requests[0].messages[1].content.find("example.com"), std::string::npos);
    EXPECT_EQ(out[0].subtitle, "example.com · 苹果派做法");
    EXPECT_EQ(out[1].subtitle, "news.example.org · Apple 新闻");
    EXPECT_EQ(out[0].target, "https://www.example.com/apple-pie");

    /* Chat 失败时回退为标题 + 站点 + 链接。 */
    chat->status = SPOT_ERR_IO;
    ASSERT_EQ(service.Search("apple", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0].subtitle, "example.com");
    EXPECT_EQ(chat->calls, 2);

    /* 关闭摘要后即使 Chat 可用也不再请求。 */
    chat->status = SPOT_OK;
    service.SetSummaryEnabled(false);
    ASSERT_EQ(service.Search("apple", 10, cancel, out), SPOT_OK);
    EXPECT_EQ(chat->calls, 2);
    EXPECT_EQ(out[0].subtitle, "example.com");

    /* Provider 失败不影响其他结果层：错误状态原样返回，由协调器丢弃本批。 */
    state->status = SPOT_ERR_IO;
    EXPECT_EQ(service.Search("apple", 10, cancel, out), SPOT_ERR_IO);
    EXPECT_TRUE(out.empty());
}

TEST(F26Test, BuildsAndParsesSummaryReplies) {
    std::vector<spot::services::AiMessage> empty;
    EXPECT_TRUE(spot::services::BuildWebSummaryMessages("", SampleResults()).empty());
    EXPECT_TRUE(spot::services::BuildWebSummaryMessages("apple", {}).empty());

    const auto messages = spot::services::BuildWebSummaryMessages("apple", SampleResults());
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_EQ(messages[0].role, "system");
    EXPECT_NE(messages[1].content.find("1 | Apple Pie Recipe | example.com"), std::string::npos);

    std::vector<std::string> summaries;
    EXPECT_EQ(
        spot::services::ParseWebSummaryReply("```json\n[{\"n\":2,\"summary\":\"新闻\"},{\"n\":2,\"summary\":\"重复\"},"
                                             "{\"n\":9,\"summary\":\"越界\"},{\"n\":1,\"summary\":\"做法\"}]\n```",
                                             2, summaries),
        SPOT_OK);
    ASSERT_EQ(summaries.size(), 2u);
    EXPECT_EQ(summaries[0], "做法");
    EXPECT_EQ(summaries[1], "新闻");

    EXPECT_EQ(spot::services::ParseWebSummaryReply(R"(["s1","s2"])", 2, summaries), SPOT_OK);
    EXPECT_EQ(summaries[0], "s1");
    EXPECT_EQ(summaries[1], "s2");

    EXPECT_EQ(spot::services::ParseWebSummaryReply("no json", 2, summaries), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseWebSummaryReply("[{\"n\":5,\"summary\":\"x\"}]", 2, summaries), SPOT_ERR_PARSE);
    EXPECT_EQ(spot::services::ParseWebSummaryReply("[]", 2, summaries), SPOT_ERR_PARSE);
}

TEST(F26Test, LauncherShowsWebSourceBadgeAndPreservesSiteInSubtitle) {
    spot::interop::Engine engine;
    spot::interop::QueryCache cache(16);
    spot_item app{};
    app.id = 1;
    app.kind = SPOT_ITEM_APP;
    app.title = spot_str_from_cstr("Apple Notes");
    app.target = spot_str_from_cstr("C:\\Tools\\apple.exe");
    ASSERT_EQ(engine.add(app), SPOT_OK);

    auto state = std::make_shared<ProviderState>();
    state->results = SampleResults();
    auto chat = std::make_shared<ChatState>();
    chat->reply = R"([{"n":1,"summary":"苹果派做法"}])";
    AiService ai;
    ai.Register(std::make_unique<FakeChatProvider>(chat, true));
    auto web =
        std::make_shared<WebSearchService>(std::make_shared<FakeWebSearchProvider>(state), &ai, WebSearchOptions{});
    web->SetEnabled(true);
    spot::services::SearchCoordinator coordinator(engine, cache, nullptr);
    coordinator.AddDeepSource(web);
    const auto model = spot::ui::LauncherViewModel::Create(coordinator, {});
    model->OnQueryChanged(L"apple");

    const auto snapshot = model->Snapshot();
    ASSERT_EQ(snapshot.size(), 3u);
    const auto found = std::find_if(snapshot.begin(), snapshot.end(),
                                    [](const spot::ui::LauncherItem& item) { return item.kind == SPOT_ITEM_WEB; });
    ASSERT_NE(found, snapshot.end());
    EXPECT_EQ(found->source, SPOT_SOURCE_WEB);
    EXPECT_EQ(found->badge, L"Source.Web");
    EXPECT_EQ(found->target, L"https://www.example.com/apple-pie");
    EXPECT_EQ(found->subtitle, L"example.com · 苹果派做法");
}

} // namespace
