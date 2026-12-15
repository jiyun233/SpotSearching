#include <gtest/gtest.h>

#include <filesystem>
#include <chrono>
#include <future>
#include <latch>
#include <memory>
#include <string>
#include <system_error>
#include <semaphore>
#include <thread>
#include <vector>

#include "spot/services/search_coordinator.h"
#include "spot/services/search_fusion.h"
#include "spot/ui/launcher_view_model.h"

using spot::interop::Engine;
using spot::interop::QueryCache;
using spot::interop::SqliteIndex;
using spot::services::SearchBatch;
using spot::services::SearchCoordinator;

namespace {

spot_item MakeItem(std::uint64_t id, const char* title, const char* target) {
    spot_item item{};
    item.id = id;
    item.kind = SPOT_ITEM_APP;
    item.title = spot_str_from_cstr(title);
    item.subtitle = spot_str_from_cstr("app");
    item.target = spot_str_from_cstr(target);
    item.use_count = 0;
    item.last_used_unix = 0;
    item.pinned = 0;
    return item;
}

struct WorkerGate {
    std::latch started{1};
    std::binary_semaphore release{0};

    static void Block(void* user, const spot_cancel_source*) {
        auto& gate = *static_cast<WorkerGate*>(user);
        gate.started.count_down();
        /* 失败断言提前退出时也不会永久挂住测试进程。 */
        (void)gate.release.try_acquire_for(std::chrono::seconds(5));
    }
};

} // namespace

class SearchCoordinatorTest : public ::testing::Test {
  protected:
    void SetUp() override {
        engine = std::make_unique<Engine>();
        cache = std::make_unique<QueryCache>(32);
        ASSERT_TRUE(engine->valid());
        ASSERT_TRUE(cache->valid());

        const spot_item code = MakeItem(1, "Visual Studio Code", "C:/Tools/Code.exe");
        const spot_item notepad = MakeItem(2, "Notepad", "C:/Tools/Notepad.exe");
        ASSERT_EQ(engine->add(code), SPOT_OK);
        ASSERT_EQ(engine->add(notepad), SPOT_OK);
    }

    std::unique_ptr<Engine> engine;
    std::unique_ptr<QueryCache> cache;
};

TEST_F(SearchCoordinatorTest, InlineExecutionEmitsFinalBatch) {
    SearchCoordinator coordinator(*engine, *cache, nullptr);

    std::vector<SearchBatch> batches;
    const std::uint64_t query_id =
        coordinator.Submit("code", [&batches](const SearchBatch& batch) { batches.push_back(batch); });

    ASSERT_GT(query_id, 0u);
    ASSERT_EQ(batches.size(), 1u);
    EXPECT_EQ(batches[0].query_id, query_id);
    EXPECT_TRUE(batches[0].is_final);
    EXPECT_EQ(batches[0].source, SPOT_SOURCE_FAST);
    ASSERT_EQ(batches[0].items.size(), 1u);
    EXPECT_EQ(batches[0].items[0].title, "Visual Studio Code");
    EXPECT_EQ(batches[0].items[0].target, "C:/Tools/Code.exe");
}

TEST_F(SearchCoordinatorTest, RefreshAppliesSourcePreferencesToLiveAndCachedResults) {
    class Files final : public spot::services::DeepSearchSource {
      public:
        std::string_view Name() const noexcept override {
            return "test files";
        }
        spot_status Search(std::string_view, std::size_t, const spot::interop::CancelSource&,
                           std::vector<spot::services::SearchItem>& out) override {
            ++calls;
            spot::services::SearchItem file;
            file.id = 4;
            file.kind = SPOT_ITEM_FILE;
            file.title = "Code notes";
            out.push_back(std::move(file));
            return SPOT_OK;
        }
        int calls = 0;
    };
    for (const auto kind : {SPOT_ITEM_APP, SPOT_ITEM_FILE}) {
        spot_cache_hit hit{};
        hit.id = kind == SPOT_ITEM_APP ? 1u : 4u;
        hit.kind = kind;
        hit.title = spot_str_from_cstr("Code");
        hit.target = spot_str_from_cstr("C:/Code");
        ASSERT_EQ(cache->record("code", hit, 0), SPOT_OK);
    }
    SearchCoordinator coordinator(*engine, *cache, nullptr);
    auto files = std::make_shared<Files>();
    coordinator.SetFileSource(files);
    std::vector<SearchBatch> batches;
    coordinator.Submit("code", [&batches](const SearchBatch& batch) { batches.push_back(batch); });
    EXPECT_EQ(files->calls, 1);
    batches.clear();
    coordinator.SetPreferences({.applications = false, .files = true});
    coordinator.Refresh();
    EXPECT_EQ(files->calls, 2);
    ASSERT_FALSE(batches.empty());
    EXPECT_TRUE(batches.back().is_final);
    ASSERT_EQ(batches.back().items.size(), 1u);
    for (const auto& batch : batches) {
        for (const auto& item : batch.items) {
            EXPECT_EQ(item.kind, SPOT_ITEM_FILE);
        }
    }
    batches.clear();
    coordinator.SetPreferences({.applications = true, .files = false});
    coordinator.Refresh();
    EXPECT_EQ(files->calls, 2);
    ASSERT_FALSE(batches.empty());
    EXPECT_TRUE(batches.back().is_final);
    ASSERT_EQ(batches.back().items.size(), 1u);
    for (const auto& batch : batches) {
        for (const auto& item : batch.items) {
            EXPECT_EQ(item.kind, SPOT_ITEM_APP);
        }
    }
}

TEST_F(SearchCoordinatorTest, EmptyQueryOnlyEmitsFinalEmptyBatch) {
    SearchCoordinator coordinator(*engine, *cache, nullptr);

    std::vector<SearchBatch> batches;
    coordinator.Submit("", [&batches](const SearchBatch& batch) { batches.push_back(batch); });

    ASSERT_EQ(batches.size(), 1u);
    EXPECT_TRUE(batches[0].items.empty());
    EXPECT_TRUE(batches[0].is_final);
}

TEST_F(SearchCoordinatorTest, CacheHitsArriveBeforeFastResults) {
    spot_cache_hit hit{};
    hit.id = 1;
    hit.kind = SPOT_ITEM_APP;
    hit.title = spot_str_from_cstr("Visual Studio Code");
    hit.subtitle = spot_str_from_cstr("app");
    hit.target = spot_str_from_cstr("C:/Tools/Code.exe");
    hit.use_count = 3;
    hit.last_used_unix = 1'700'000'000ull;
    ASSERT_EQ(cache->record("code", hit, 1'700'000'000ull), SPOT_OK);

    SearchCoordinator coordinator(*engine, *cache, nullptr);

    std::vector<SearchBatch> batches;
    coordinator.Submit("code", [&batches](const SearchBatch& batch) { batches.push_back(batch); });

    ASSERT_EQ(batches.size(), 2u);
    EXPECT_EQ(batches[0].source, SPOT_SOURCE_CACHE);
    EXPECT_FALSE(batches[0].is_final);
    EXPECT_EQ(batches[1].source, SPOT_SOURCE_FAST);
    EXPECT_TRUE(batches[1].is_final);
}

TEST_F(SearchCoordinatorTest, NewQueryInvalidatesPreviousQueryId) {
    SearchCoordinator coordinator(*engine, *cache, nullptr);

    std::vector<std::uint64_t> first_sink_ids;
    coordinator.Submit("code",
                       [&first_sink_ids](const SearchBatch& batch) { first_sink_ids.push_back(batch.query_id); });
    const std::uint64_t second = coordinator.Submit("notepad", [](const SearchBatch&) {});

    ASSERT_FALSE(first_sink_ids.empty());
    for (const std::uint64_t id : first_sink_ids) {
        EXPECT_LT(id, second);
    }
    EXPECT_EQ(coordinator.last_query_id(), second);
}

TEST_F(SearchCoordinatorTest, MaxResultsIsEnforced) {
    for (std::uint64_t id = 10; id < 40; ++id) {
        const spot_item item = MakeItem(id, "app entry", "C:/Tools/app.exe");
        ASSERT_EQ(engine->add(item), SPOT_OK);
    }

    SearchCoordinator coordinator(*engine, *cache, nullptr);
    coordinator.SetMaxResults(3);

    std::vector<SearchBatch> batches;
    coordinator.Submit("app", [&batches](const SearchBatch& batch) { batches.push_back(batch); });

    ASSERT_EQ(batches.size(), 1u);
    EXPECT_EQ(batches[0].items.size(), 3u);
}

TEST_F(SearchCoordinatorTest, SubmitAfterShutdownReturnsZero) {
    SearchCoordinator coordinator(*engine, *cache, nullptr);
    coordinator.Shutdown();

    EXPECT_EQ(coordinator.Submit("code", [](const SearchBatch&) {}), 0u);
}

TEST_F(SearchCoordinatorTest, RapidInputKeepsOnlyLatestPendingQuery) {
    WorkerGate gate;
    auto pool = std::make_shared<spot::interop::ThreadPool>(1, 1);
    ASSERT_EQ(pool->submit(&WorkerGate::Block, &gate, nullptr), SPOT_OK);
    gate.started.wait();
    auto coordinator = std::make_unique<SearchCoordinator>(*engine, *cache, pool);
    std::vector<SearchBatch> batches;
    const auto sink = [&batches](const SearchBatch& batch) { batches.push_back(batch); };
    for (int i = 0; i < 1000; ++i) {
        EXPECT_NE(coordinator->Submit("code", sink), 0u);
    }
    const auto latest = coordinator->Submit("notepad", sink);
    EXPECT_EQ(pool->pending(), 1u);
    std::promise<void> complete;
    const auto final_id = coordinator->Submit("notepad", [&batches, &complete](const SearchBatch& batch) {
        batches.push_back(batch);
        if (batch.is_final) {
            complete.set_value();
        }
    });
    EXPECT_GT(final_id, latest);
    gate.release.release();
    EXPECT_EQ(complete.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
    coordinator.reset();
    ASSERT_EQ(batches.size(), 1u);
    EXPECT_EQ(batches[0].query_id, final_id);
    ASSERT_EQ(batches[0].items.size(), 1u);
    EXPECT_EQ(batches[0].items[0].title, "Notepad");
}

TEST_F(SearchCoordinatorTest, FullQueueRejectsSearchWithoutInlineExecution) {
    WorkerGate gate;
    auto pool = std::make_shared<spot::interop::ThreadPool>(1, 1);
    ASSERT_EQ(pool->submit(&WorkerGate::Block, &gate, nullptr), SPOT_OK);
    gate.started.wait();
    ASSERT_EQ(pool->submit([](void*, const spot_cancel_source*) {}, nullptr, nullptr), SPOT_OK);
    SearchCoordinator coordinator(*engine, *cache, pool);
    bool called = false;
    EXPECT_EQ(coordinator.Submit("code", [&called](const SearchBatch&) { called = true; }), 0u);
    EXPECT_FALSE(called);
    gate.release.release();
}

TEST_F(SearchCoordinatorTest, DestructionWaitsForQueuedCallbackWhilePoolStaysAlive) {
    WorkerGate gate;
    auto pool = std::make_shared<spot::interop::ThreadPool>(1, 1);
    ASSERT_EQ(pool->submit(&WorkerGate::Block, &gate, nullptr), SPOT_OK);
    gate.started.wait();
    auto coordinator = std::make_unique<SearchCoordinator>(*engine, *cache, pool);
    bool called = false;
    ASSERT_NE(coordinator->Submit("code", [&called](const SearchBatch&) { called = true; }), 0u);
    std::promise<void> destroying;
    auto destroyed = std::async(std::launch::async, [&coordinator, &destroying] {
        coordinator->Shutdown();
        destroying.set_value();
        coordinator.reset();
    });
    destroying.get_future().wait();
    EXPECT_EQ(destroyed.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    gate.release.release();
    EXPECT_EQ(destroyed.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    destroyed.get();
    EXPECT_FALSE(called);
}

TEST_F(SearchCoordinatorTest, CancelFromSinkSuppressesLaterBatches) {
    spot_cache_hit hit{};
    hit.id = 1;
    hit.title = spot_str_from_cstr("Cached Code");
    hit.target = spot_str_from_cstr("C:/Tools/Code.exe");
    ASSERT_EQ(cache->record("code", hit, 1'700'000'000ull), SPOT_OK);
    SearchCoordinator coordinator(*engine, *cache, nullptr);
    std::vector<SearchBatch> batches;
    coordinator.Submit("code", [&coordinator, &batches](const SearchBatch& batch) {
        batches.push_back(batch);
        coordinator.Cancel(batch.query_id);
    });
    ASSERT_EQ(batches.size(), 1u);
    EXPECT_EQ(batches[0].source, SPOT_SOURCE_CACHE);
    EXPECT_FALSE(batches[0].is_final);
    EXPECT_EQ(coordinator.Submit("notepad", [](const SearchBatch&) {}), 2u);
}

TEST_F(SearchCoordinatorTest, IndexSourceEmitsSecondFinalBatch) {
    const std::filesystem::path database = std::filesystem::temp_directory_path() / "spot_coordinator_index_test.db";
    std::error_code error;
    std::filesystem::remove(database, error);
    std::filesystem::remove(database.string() + "-wal", error);
    std::filesystem::remove(database.string() + "-shm", error);

    SqliteIndex index;
    ASSERT_EQ(index.open(database.string()), SPOT_OK);

    spot_index_entry entry{};
    entry.id = 99;
    entry.kind = SPOT_ITEM_FILE;
    entry.title = spot_str_from_cstr("quarterly-report.xlsx");
    entry.subtitle = spot_str_from_cstr("C:/Docs");
    entry.target = spot_str_from_cstr("C:/Docs/quarterly-report.xlsx");
    ASSERT_EQ(index.upsert(&entry, 1), SPOT_OK);

    SearchCoordinator coordinator(*engine, *cache, nullptr);
    coordinator.SetIndexSource(&index);

    std::vector<SearchBatch> batches;
    coordinator.Submit("quarterly", [&batches](const SearchBatch& batch) { batches.push_back(batch); });

    ASSERT_EQ(batches.size(), 2u);
    EXPECT_EQ(batches[0].source, SPOT_SOURCE_FAST);
    EXPECT_FALSE(batches[0].is_final);
    EXPECT_TRUE(batches[0].items.empty());
    EXPECT_EQ(batches[1].source, SPOT_SOURCE_INDEX);
    EXPECT_TRUE(batches[1].is_final);
    ASSERT_EQ(batches[1].items.size(), 1u);
    EXPECT_EQ(batches[1].items[0].id, 99u);
    EXPECT_EQ(batches[1].items[0].title, "quarterly-report.xlsx");
    EXPECT_EQ(batches[1].items[0].target, "C:/Docs/quarterly-report.xlsx");

    coordinator.SetIndexSource(nullptr);
    std::filesystem::remove(database, error);
    std::filesystem::remove(database.string() + "-wal", error);
    std::filesystem::remove(database.string() + "-shm", error);
}

TEST_F(SearchCoordinatorTest, CrossLayerDuplicateIsFusedAndRescoredForViewModel) {
    class DeepDuplicate final : public spot::services::DeepSearchSource {
      public:
        std::string_view Name() const noexcept override {
            return "deep_duplicate";
        }
        spot_status Search(std::string_view, std::size_t, const spot::interop::CancelSource&,
                           std::vector<spot::services::SearchItem>& out) override {
            spot::services::SearchItem item;
            item.id = 7;
            item.kind = SPOT_ITEM_FILE;
            item.source = SPOT_SOURCE_DEEP;
            item.score = 4000;
            item.title = "Visual Studio Code";
            item.target = "c:/tools/code.exe";
            out.push_back(std::move(item));
            return SPOT_OK;
        }
    };
    SearchCoordinator coordinator(*engine, *cache, nullptr);
    coordinator.AddDeepSource(std::make_shared<DeepDuplicate>());
    const auto model = spot::ui::LauncherViewModel::Create(coordinator, {});
    model->OnQueryChanged(L"code");
    const auto snapshot = model->Snapshot();
    ASSERT_EQ(snapshot.size(), 1u);
    EXPECT_EQ(snapshot[0].source, SPOT_SOURCE_DEEP);
    EXPECT_EQ(snapshot[0].score, 4000u + spot::services::kFusionAgreementBonus);
}
