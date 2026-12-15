#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "spot/platform/utf.h"
#include "spot/services/ai_provider.h"
#include "spot/services/ai_service.h"
#include "spot/services/content_extractor.h"
#include "spot/services/embedding_search.h"
#include "spot/services/search_fusion.h"
#include "spot/services/vector_index.h"
#include "spot/ui/launcher_view_model.h"

namespace {

using spot::interop::CancelSource;
using spot::services::AiCapability;
using spot::services::AiEmbeddingRequest;
using spot::services::AiEmbeddingResult;
using spot::services::AiProvider;
using spot::services::AiService;
using spot::services::ContentFile;
using spot::services::EmbeddingIndexStats;
using spot::services::EmbeddingSearchOptions;
using spot::services::EmbeddingSearchService;
using spot::services::ExtractedContent;
using spot::services::SearchItem;
using spot::services::VectorIndex;
using spot::services::VectorRecord;

struct EmbedState {
    int calls = 0;
    bool fail = false;
    std::vector<std::string> inputs;
};

class FakeEmbeddingProvider final : public AiProvider {
  public:
    explicit FakeEmbeddingProvider(std::shared_ptr<EmbedState> state, bool embedding = true)
        : state_(std::move(state)), embedding_(embedding) {}

    std::string_view Id() const noexcept override {
        return "fake-embed";
    }

    std::uint32_t Capabilities() const noexcept override {
        return embedding_ ? spot::services::ToMask(AiCapability::Chat) | spot::services::ToMask(AiCapability::Embedding)
                          : spot::services::ToMask(AiCapability::Chat);
    }

    AiEmbeddingResult Embed(const AiEmbeddingRequest& request, const CancelSource& cancel) override {
        ++state_->calls;
        for (const auto& input : request.inputs) {
            state_->inputs.push_back(input);
        }
        AiEmbeddingResult result;
        if (cancel.cancelled()) {
            result.status = SPOT_ERR_CANCELLED;
            return result;
        }
        if (state_->fail) {
            result.status = SPOT_ERR_IO;
            return result;
        }
        result.status = SPOT_OK;
        for (const std::string& input : request.inputs) {
            result.vectors.push_back(EmbedText(input));
        }
        return result;
    }

    static std::vector<float> EmbedText(std::string_view text) {
        const bool apple = text.find("apple") != std::string_view::npos;
        const bool banana = text.find("banana") != std::string_view::npos;
        if (apple && !banana) {
            return {1.0f, 0.0f, 0.05f};
        }
        if (banana && !apple) {
            return {0.0f, 1.0f, 0.05f};
        }
        return {0.25f, 0.25f, 0.5f};
    }

  private:
    std::shared_ptr<EmbedState> state_;
    bool embedding_;
};

class F25Test : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        root_ = std::filesystem::temp_directory_path() /
                ("spot_f25_" + std::string(info->test_suite_name()) + "_" + std::string(info->name()));
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        ASSERT_TRUE(std::filesystem::create_directories(root_ / "allowed", error));
        ASSERT_FALSE(error);
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    std::filesystem::path WriteFile(const std::filesystem::path& relative, std::string_view content) {
        const auto path = root_ / relative;
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream.write(content.data(), static_cast<std::streamsize>(content.size()));
        stream.close();
        return path;
    }

    static std::string Utf8(const std::filesystem::path& path) {
        return spot::platform::ToUtf8(path.native());
    }

    std::filesystem::path root_;
};

/* ------------------------------------------------------------------ 向量存储 */

TEST_F(F25Test, VectorIndexRoundTripsAndRanksByCosine) {
    VectorIndex index;
    VectorRecord first;
    first.file_id = 1;
    first.mtime_ticks = 10;
    first.size_bytes = 100;
    first.path = "C:\\Docs\\a.txt";
    first.content_hash = "h1";
    first.model = "m";
    first.values = {1.0f, 0.0f, 0.0f};
    VectorRecord second = first;
    second.file_id = 2;
    second.path = "C:\\Docs\\b.txt";
    second.values = {0.0f, 1.0f, 0.0f};
    VectorRecord other_model = second;
    other_model.file_id = 3;
    other_model.model = "other";
    other_model.values = {1.0f, 0.0f, 0.0f};
    VectorRecord wrong_dim = first;
    wrong_dim.file_id = 4;
    wrong_dim.values = {1.0f, 0.0f};

    index.UpsertFile(1, {first});
    index.UpsertFile(2, {second});
    index.UpsertFile(3, {other_model});
    index.UpsertFile(4, {wrong_dim});
    EXPECT_EQ(index.size(), 4u);
    EXPECT_EQ(index.file_count(), 4u);
    EXPECT_TRUE(index.HasMatchingRecord(1, 10, 100, "C:\\Docs\\a.txt", "m"));
    EXPECT_FALSE(index.HasMatchingRecord(1, 11, 100, "C:\\Docs\\a.txt", "m"));

    const auto path = root_ / "vectors.bin";
    ASSERT_EQ(index.Save(path), SPOT_OK);
    VectorIndex loaded;
    ASSERT_EQ(loaded.Load(path), SPOT_OK);
    EXPECT_EQ(loaded.size(), 4u);
    EXPECT_EQ(loaded.Records().front().path, "C:\\Docs\\a.txt");

    const CancelSource cancel;
    const auto matches = loaded.Search({1.0f, 0.0f, 0.0f}, "m", 10, cancel);
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(matches[0].file_id, 1);
    EXPECT_NEAR(matches[0].score, 1.0f, 0.001f);
    EXPECT_EQ(matches[0].path, "C:\\Docs\\a.txt");
    EXPECT_EQ(matches[1].file_id, 2);

    /* 同文件多分块只保留最高分；Reload 后模型过滤仍生效。 */
    VectorRecord chunk = first;
    chunk.chunk = 1;
    chunk.values = {0.5f, 0.5f, 0.5f};
    loaded.UpsertFile(1, {first, chunk});
    EXPECT_EQ(loaded.size(), 5u);
    EXPECT_EQ(loaded.file_count(), 4u);
    ASSERT_EQ(loaded.RetainFiles({2, 3}), 3u); /* 移除文件 1 的两条与文件 4 的一条 */
    EXPECT_EQ(loaded.file_count(), 2u);
    EXPECT_EQ(loaded.Search({1.0f, 0.0f, 0.0f}, "other", 10, cancel).size(), 1u);

    ASSERT_EQ(loaded.Save(path), SPOT_OK);
    VectorIndex missing;
    EXPECT_EQ(missing.Load(root_ / "missing.bin"), SPOT_ERR_NOT_FOUND);
    WriteFile("broken.bin", "not a vector file");
    VectorIndex broken;
    EXPECT_EQ(broken.Load(root_ / "broken.bin"), SPOT_ERR_PARSE);
    EXPECT_TRUE(broken.Records().empty());
}

/* ------------------------------------------------------------------ 内容提取与授权 */

TEST_F(F25Test, ExtractsTextChunksContentAndAuthorizesDirectories) {
    const auto allowed = root_ / "allowed";
    const auto inside = WriteFile("allowed/note.txt", "apple pie\nbanana bread");
    const auto outside = WriteFile("outside/secret.txt", "top secret apple");
    WriteFile("allowed/data.bin", "binary-ish");

    ExtractedContent content;
    ASSERT_EQ(spot::services::ExtractContent(inside, content), SPOT_OK);
    EXPECT_EQ(content.text, "apple pie\nbanana bread");
    EXPECT_FALSE(content.truncated);
    EXPECT_EQ(spot::services::ExtractContent(root_ / "allowed/data.bin", content), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(spot::services::ExtractContent(root_ / "allowed/missing.txt", content), SPOT_ERR_IO);

    const std::vector<std::string> dirs{Utf8(allowed)};
    EXPECT_TRUE(spot::services::IsAuthorizedContentPath(Utf8(inside), dirs));
    EXPECT_FALSE(spot::services::IsAuthorizedContentPath(Utf8(outside), dirs));
    EXPECT_FALSE(spot::services::IsAuthorizedContentPath(Utf8(inside), {}));
    EXPECT_FALSE(spot::services::IsAuthorizedContentPath(Utf8(root_ / "allowed2/a.txt"), dirs));
    std::string upper = Utf8(inside);
    for (char& value : upper) {
        if (value >= 'a' && value <= 'z') {
            value = static_cast<char>(value - 'a' + 'A');
        }
    }
    EXPECT_TRUE(spot::services::IsAuthorizedContentPath(upper, dirs));

    const std::string utf8 = "你好，世界！这是用于分块测试的文本。apple banana";
    const auto chunks = spot::services::ChunkContent(utf8, 12, 4);
    ASSERT_GE(chunks.size(), 2u);
    for (const std::string& chunk : chunks) {
        ASSERT_FALSE(chunk.empty());
        ASSERT_LE(chunk.size(), 12u);
        EXPECT_FALSE((static_cast<unsigned char>(chunk.front()) & 0xc0) == 0x80);
    }
    EXPECT_EQ(spot::services::ContentHash("abc"), spot::services::ContentHash("abc"));
    EXPECT_NE(spot::services::ContentHash("abc"), spot::services::ContentHash("abd"));
}

/* ------------------------------------------------------------------ 向量语义搜索 */

TEST_F(F25Test, DisabledOrUnauthorizedNeverSendsRequests) {
    const auto file = WriteFile("allowed/a.txt", "apple recipe");
    auto state = std::make_shared<EmbedState>();
    AiService ai;
    ai.Register(std::make_unique<FakeEmbeddingProvider>(state));

    EmbeddingSearchOptions options;
    options.model = "m";
    options.authorized_directories = {Utf8(root_ / "allowed")};
    EmbeddingSearchService service(ai, root_ / "vectors.bin", options);
    const std::vector<ContentFile> files{{.id = 1, .path = Utf8(file)}};
    const CancelSource cancel;
    std::vector<SearchItem> out;

    /* 默认关闭：同步与查询都不发请求。 */
    EXPECT_EQ(service.Sync(files, cancel), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(service.Search("apple", 10, cancel, out), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(state->calls, 0);

    /* 开启但未授权任何目录：同样零请求。 */
    service.SetEnabled(true);
    EmbeddingSearchOptions no_dirs = options;
    no_dirs.authorized_directories.clear();
    service.SetOptions(no_dirs);
    EXPECT_EQ(service.Sync(files, cancel), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(service.Search("apple", 10, cancel, out), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(state->calls, 0);

    /* 开启了目录但文件不在授权目录内：不读取也不上传。 */
    EmbeddingSearchOptions other_dir = options;
    other_dir.authorized_directories = {Utf8(root_ / "allowed2")};
    service.SetOptions(other_dir);
    EXPECT_EQ(service.Sync(files, cancel), SPOT_OK);
    EXPECT_EQ(service.indexed_files(), 0u);
    EXPECT_EQ(state->calls, 0);
    EXPECT_EQ(service.Search("apple", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());
    EXPECT_EQ(state->calls, 0);
}

TEST_F(F25Test, IndexesAuthorizedTextAndSearchesByVector) {
    const auto apple = WriteFile("allowed/apple.txt", "apple pie recipe");
    const auto banana = WriteFile("allowed/banana.txt", "banana smoothie recipe");
    const auto secret = WriteFile("outside/secret.txt", "apple top secret");
    auto state = std::make_shared<EmbedState>();
    AiService ai;
    ai.Register(std::make_unique<FakeEmbeddingProvider>(state));

    EmbeddingSearchOptions options;
    options.model = "m";
    options.authorized_directories = {Utf8(root_ / "allowed")};
    options.min_score = 0.25f;
    EmbeddingSearchService service(ai, root_ / "vectors.bin", options);
    service.SetEnabled(true);
    ASSERT_EQ(service.Load(), SPOT_OK);

    const std::vector<ContentFile> files{
        {.id = 1, .path = Utf8(apple)}, {.id = 2, .path = Utf8(banana)}, {.id = 3, .path = Utf8(secret)}};
    const CancelSource cancel;
    EmbeddingIndexStats stats;
    ASSERT_EQ(service.Sync(files, cancel, &stats), SPOT_OK);
    EXPECT_EQ(stats.indexed_files, 2u);
    EXPECT_EQ(stats.indexed_chunks, 2u);
    EXPECT_EQ(service.indexed_files(), 2u);
    EXPECT_EQ(state->calls, 2); /* 每个授权文件一次 Embedding 请求 */
    EXPECT_EQ(state->inputs.size(), 2u);
    ASSERT_TRUE(std::filesystem::exists(root_ / "vectors.bin"));

    std::vector<SearchItem> out;
    ASSERT_EQ(service.Search("apple", 10, cancel, out), SPOT_OK);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].id, 1u);
    EXPECT_EQ(out[0].kind, SPOT_ITEM_FILE);
    EXPECT_EQ(out[0].source, SPOT_SOURCE_DEEP);
    EXPECT_EQ(out[0].title, "apple.txt");
    EXPECT_EQ(out[0].target, Utf8(apple));
    EXPECT_GT(out[0].score, 300u);
    EXPECT_EQ(state->calls, 3);

    /* 元数据未变化时再次同步不重复请求。 */
    stats = {};
    ASSERT_EQ(service.Sync(files, cancel, &stats), SPOT_OK);
    EXPECT_EQ(stats.skipped_files, 2u);
    EXPECT_EQ(stats.indexed_files, 0u);
    EXPECT_EQ(state->calls, 3);

    /* 文件内容变化后只重建该文件向量。 */
    WriteFile("allowed/apple.txt", "apple banana hybrid recipe with more text");
    stats = {};
    ASSERT_EQ(service.Sync(files, cancel, &stats), SPOT_OK);
    EXPECT_EQ(stats.indexed_files, 1u);
    EXPECT_EQ(state->calls, 4);
    EXPECT_EQ(service.indexed_files(), 2u);

    /* 收回授权后旧向量被清理，且不发送请求。 */
    EmbeddingSearchOptions revoked = options;
    revoked.authorized_directories = {Utf8(root_ / "allowed2")};
    service.SetOptions(revoked);
    stats = {};
    ASSERT_EQ(service.Sync(files, cancel, &stats), SPOT_OK);
    EXPECT_EQ(stats.removed_vectors, 2u);
    EXPECT_EQ(service.indexed_files(), 0u);
    EXPECT_EQ(state->calls, 4);
}

TEST_F(F25Test, SkipsWithoutCapabilityAndPropagatesFailureAndCancel) {
    const auto file = WriteFile("allowed/a.txt", "apple recipe");
    const std::vector<ContentFile> files{{.id = 1, .path = Utf8(file)}};
    EmbeddingSearchOptions options;
    options.model = "m";
    options.authorized_directories = {Utf8(root_ / "allowed")};

    auto no_embed_state = std::make_shared<EmbedState>();
    AiService no_embed_ai;
    no_embed_ai.Register(std::make_unique<FakeEmbeddingProvider>(no_embed_state, false));
    EmbeddingSearchService no_embed(no_embed_ai, root_ / "no_embed.bin", options);
    no_embed.SetEnabled(true);
    const CancelSource cancel;
    std::vector<SearchItem> out;
    EXPECT_EQ(no_embed.Sync(files, cancel), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(no_embed.Search("apple", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());
    EXPECT_EQ(no_embed_state->calls, 0);

    auto fail_state = std::make_shared<EmbedState>();
    fail_state->fail = true;
    AiService fail_ai;
    fail_ai.Register(std::make_unique<FakeEmbeddingProvider>(fail_state));
    EmbeddingSearchService failing(fail_ai, root_ / "fail.bin", options);
    failing.SetEnabled(true);
    EmbeddingIndexStats stats;
    EXPECT_EQ(failing.Sync(files, cancel, &stats), SPOT_ERR_IO);
    EXPECT_EQ(stats.failed_files, 1u);
    EXPECT_EQ(failing.indexed_files(), 0u);
    EXPECT_EQ(fail_state->calls, 1);

    auto cancel_state = std::make_shared<EmbedState>();
    AiService cancel_ai;
    cancel_ai.Register(std::make_unique<FakeEmbeddingProvider>(cancel_state));
    EmbeddingSearchService cancelled_service(cancel_ai, root_ / "cancel.bin", options);
    cancelled_service.SetEnabled(true);
    CancelSource cancelled;
    cancelled.cancel();
    EXPECT_EQ(cancelled_service.Sync(files, cancelled), SPOT_ERR_CANCELLED);
    EXPECT_EQ(cancel_state->calls, 0);
}

TEST_F(F25Test, SearchWithEmptyIndexDoesNotEmbedQuery) {
    auto state = std::make_shared<EmbedState>();
    AiService ai;
    ai.Register(std::make_unique<FakeEmbeddingProvider>(state));
    EmbeddingSearchOptions options;
    options.model = "m";
    options.authorized_directories = {Utf8(root_ / "allowed")};
    EmbeddingSearchService service(ai, root_ / "empty.bin", options);
    service.SetEnabled(true);
    const CancelSource cancel;
    std::vector<SearchItem> out;
    EXPECT_EQ(service.Search("apple", 10, cancel, out), SPOT_OK);
    EXPECT_TRUE(out.empty());
    EXPECT_EQ(state->calls, 0);
}

/* ------------------------------------------------------------------ 结果融合 */

TEST(FusionTest, DeduplicatesByNormalizedKeyAndPreservesSourceTags) {
    SearchItem fast;
    fast.id = 1;
    fast.kind = SPOT_ITEM_FILE;
    fast.source = SPOT_SOURCE_FAST;
    fast.score = 800;
    fast.target = "C:\\Docs\\Report.TXT";
    SearchItem indexed = fast;
    indexed.id = 2;
    indexed.source = SPOT_SOURCE_INDEX;
    indexed.score = 900;
    indexed.target = "c:/docs/report.txt/";
    SearchItem web;
    web.id = 3;
    web.kind = SPOT_ITEM_WEB;
    web.source = SPOT_SOURCE_DEEP;
    web.score = 850;
    web.target = "https://Example.com/Page/";
    SearchItem web_duplicate = web;
    web_duplicate.id = 4;
    web_duplicate.source = SPOT_SOURCE_PLUGIN;
    web_duplicate.score = 950;
    web_duplicate.target = "https://example.com/page";
    SearchItem other = fast;
    other.id = 5;
    other.target = "C:\\Docs\\Other.txt";
    other.score = 700;

    EXPECT_EQ(spot::services::SearchFusionKey(fast), spot::services::SearchFusionKey(indexed));
    EXPECT_EQ(spot::services::SearchFusionKey(web), spot::services::SearchFusionKey(web_duplicate));
    EXPECT_NE(spot::services::SearchFusionKey(fast), spot::services::SearchFusionKey(other));

    std::vector<SearchItem> items{fast, indexed, web, web_duplicate, other};
    spot::services::FuseSearchResults(items, 10);
    ASSERT_EQ(items.size(), 3u);
    EXPECT_EQ(items[0].id, 4u);
    EXPECT_EQ(items[0].source, SPOT_SOURCE_PLUGIN);
    EXPECT_EQ(items[1].id, 2u);
    EXPECT_EQ(items[1].source, SPOT_SOURCE_INDEX);
    EXPECT_EQ(items[2].id, 5u);
    EXPECT_EQ(items[2].source, SPOT_SOURCE_FAST);

    items = {fast, indexed, web, web_duplicate, other};
    spot::services::FuseSearchResults(items, 2);
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].id, 4u);
    EXPECT_EQ(items[1].id, 2u);
}

TEST(FusionTest, RescoresCrossSourceAgreementAndStaysIdempotent) {
    SearchItem shared_low;
    shared_low.id = 21;
    shared_low.kind = SPOT_ITEM_FILE;
    shared_low.source = SPOT_SOURCE_FAST;
    shared_low.score = 800;
    shared_low.target = "C:////Docs////Shared.txt";
    SearchItem shared_high = shared_low;
    shared_high.id = 22;
    shared_high.source = SPOT_SOURCE_INDEX;
    shared_high.score = 850;
    shared_high.target = "c:/docs/shared.txt";
    SearchItem unique;
    unique.id = 20;
    unique.kind = SPOT_ITEM_FILE;
    unique.source = SPOT_SOURCE_FAST;
    unique.score = 860;
    unique.target = "C:////Docs////Unique.txt";

    std::vector<SearchItem> items{shared_low, shared_high, unique};
    spot::services::FuseSearchResults(items, 10);
    ASSERT_EQ(items.size(), 2u);
    /* 同实体来自两级来源：850 + 25 = 875，超过原本更高的 860 唯一结果。 */
    ASSERT_EQ(items[0].id, 22u);
    EXPECT_EQ(items[0].source, SPOT_SOURCE_INDEX);
    EXPECT_EQ(items[0].score, 850u + spot::services::kFusionAgreementBonus);
    EXPECT_EQ(items[1].id, 20u);
    EXPECT_EQ(items[1].score, 860u);

    /* 幂等：对已融合结果再次融合不得重复加共识分。 */
    spot::services::FuseSearchResults(items, 10);
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].score, 850u + spot::services::kFusionAgreementBonus);

    /* 三个不同来源：900 + 2×25 = 950；同来源重复不重复加分。 */
    std::vector<SearchItem> three{shared_low, shared_high, shared_high};
    SearchItem deep = shared_high;
    deep.id = 23;
    deep.source = SPOT_SOURCE_DEEP;
    deep.score = 900;
    three.push_back(deep);
    spot::services::FuseSearchResults(three, 10);
    ASSERT_EQ(three.size(), 1u);
    EXPECT_EQ(three[0].id, 23u);
    EXPECT_EQ(three[0].score, 900u + 2u * spot::services::kFusionAgreementBonus);

    std::vector<SearchItem> same_source{shared_low, shared_high};
    same_source[0].source = SPOT_SOURCE_INDEX;
    same_source[0].target = shared_high.target;
    spot::services::FuseSearchResults(same_source, 10);
    ASSERT_EQ(same_source.size(), 1u);
    EXPECT_EQ(same_source[0].score, 850u);
}

TEST_F(F25Test, ViewModelFusesLocalAndDeepDuplicatePaths) {
    spot::interop::Engine engine;
    spot::interop::QueryCache cache(16);
    spot_item app{};
    app.id = 42;
    app.kind = SPOT_ITEM_APP;
    app.title = spot_str_from_cstr("Report");
    app.target = spot_str_from_cstr("C:\\file");
    ASSERT_EQ(engine.add(app), SPOT_OK);

    class DuplicateSource final : public spot::services::DeepSearchSource {
      public:
        std::string_view Name() const noexcept override {
            return "duplicate";
        }
        spot_status Search(std::string_view, std::size_t, const CancelSource&, std::vector<SearchItem>& out) override {
            SearchItem item;
            item.id = 99;
            item.kind = SPOT_ITEM_FILE;
            item.source = SPOT_SOURCE_DEEP;
            item.score = 5000;
            item.title = "Report online";
            item.target = "C:\\FILE";
            out.push_back(std::move(item));
            return SPOT_OK;
        }
    };

    spot::services::SearchCoordinator coordinator(engine, cache, nullptr);
    coordinator.AddDeepSource(std::make_shared<DuplicateSource>());
    const auto model = spot::ui::LauncherViewModel::Create(coordinator, {});
    model->OnQueryChanged(L"report");
    const auto snapshot = model->Snapshot();
    ASSERT_EQ(snapshot.size(), 1u);
    EXPECT_EQ(snapshot[0].source, SPOT_SOURCE_DEEP);
    EXPECT_EQ(snapshot[0].badge, L"Source.Deep");
    EXPECT_EQ(snapshot[0].score, 5000u + spot::services::kFusionAgreementBonus);
}

} // namespace
