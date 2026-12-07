#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "spot/services/search_coordinator.h"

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
