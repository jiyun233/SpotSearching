#include <gtest/gtest.h>

#include <cstdio>
#include <memory>
#include <string>

#include "spot/core/interop.hpp"
#include "spot/search/engine.h"

namespace {

constexpr std::uint64_t kNow = 1'700'000'000ull;

spot_item MakeItem(std::uint64_t id, const char* title, const char* target, const char* keywords = nullptr) {
    spot_item item{};
    item.id = id;
    item.kind = SPOT_ITEM_APP;
    item.title = spot_str_from_cstr(title);
    item.subtitle = spot_str_from_cstr("subtitle");
    item.target = spot_str_from_cstr(target);
    item.keywords = spot_str_from_cstr(keywords);
    return item;
}

} // namespace

class EngineTest : public ::testing::Test {
  protected:
    void SetUp() override {
        engine = spot_fast_engine_create();
        ASSERT_NE(engine, nullptr);
        spot_result_list_init(&results);
    }

    void TearDown() override {
        spot_result_list_free(&results);
        spot_fast_engine_destroy(engine);
    }

    spot_fast_engine* engine = nullptr;
    spot_result_list results{};
};

TEST_F(EngineTest, SearchReturnsMatchingItems) {
    const spot_item item = MakeItem(1, "Visual Studio Code", "C:/Tools/Code.exe");
    ASSERT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);
    EXPECT_EQ(spot_fast_engine_size(engine), 1u);

    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("code"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 1u);
    EXPECT_EQ(results.items[0].source, SPOT_SOURCE_FAST);
}

TEST_F(EngineTest, DuplicateIdIsRejected) {
    const spot_item item = MakeItem(1, "Notepad", "C:/Tools/Notepad.exe");
    ASSERT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);
    EXPECT_EQ(spot_fast_engine_add(engine, &item), SPOT_ERR_ALREADY_EXISTS);
    EXPECT_EQ(spot_fast_engine_add(engine, nullptr), SPOT_ERR_INVALID_ARGUMENT);
}

TEST_F(EngineTest, RemovedItemIsNoLongerFound) {
    const spot_item item = MakeItem(1, "Notepad", "C:/Tools/Notepad.exe");
    ASSERT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);
    ASSERT_EQ(spot_fast_engine_remove(engine, 1), SPOT_OK);
    EXPECT_EQ(spot_fast_engine_remove(engine, 1), SPOT_ERR_NOT_FOUND);

    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("notepad"), kNow, 10, nullptr, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST_F(EngineTest, TitleMatchOutranksTargetOnlyMatch) {
    const spot_item title_match = MakeItem(1, "Code", "C:/Tools/A.exe");
    const spot_item target_match = MakeItem(2, "Editor", "C:/Tools/Code.exe");
    ASSERT_EQ(spot_fast_engine_add(engine, &title_match), SPOT_OK);
    ASSERT_EQ(spot_fast_engine_add(engine, &target_match), SPOT_OK);

    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("code"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 2u);
    EXPECT_EQ(results.items[0].id, 1u);
}

TEST_F(EngineTest, KeywordsAreSearchable) {
    const spot_item item = MakeItem(1, "Visual Studio Code", "C:/Tools/Code.exe", "vsc editor");
    ASSERT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);

    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("editor"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
}

TEST_F(EngineTest, LimitAndOrderingAreRespected) {
    for (std::uint64_t i = 1; i <= 20; ++i) {
        char title[32];
        snprintf(title, sizeof(title), "app %02llu", static_cast<unsigned long long>(i));
        const spot_item item = MakeItem(i, title, "C:/Tools/app.exe");
        ASSERT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);
    }

    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("app"), kNow, 5, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 5u);

    for (std::size_t i = 1; i < results.count; ++i) {
        EXPECT_GE(results.items[i - 1].score, results.items[i].score);
    }
}

TEST_F(EngineTest, PinnedItemComesFirst) {
    const spot_item normal = MakeItem(1, "Code A", "C:/Tools/A.exe");
    spot_item pinned = MakeItem(2, "Zebra Code", "C:/Tools/Z.exe");
    pinned.pinned = 1;

    ASSERT_EQ(spot_fast_engine_add(engine, &normal), SPOT_OK);
    ASSERT_EQ(spot_fast_engine_add(engine, &pinned), SPOT_OK);

    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("code"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 2u);
    EXPECT_EQ(results.items[0].id, 2u);
}

TEST_F(EngineTest, CancelledSearchReturnsCancelledStatus) {
    const spot_item item = MakeItem(1, "Visual Studio Code", "C:/Tools/Code.exe");
    ASSERT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);

    spot_cancel_source* cancel = spot_cancel_source_create();
    spot_cancel_source_cancel(cancel);

    const spot_status status = spot_fast_engine_search(engine, spot_str_from_cstr("code"), kNow, 10, cancel, &results);
    EXPECT_EQ(status, SPOT_ERR_CANCELLED);
    EXPECT_EQ(results.count, 0u);

    spot_cancel_source_release(cancel);
}

TEST_F(EngineTest, EmptyQueryReturnsNothing) {
    const spot_item item = MakeItem(1, "Visual Studio Code", "C:/Tools/Code.exe");
    ASSERT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);

    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_empty(), kNow, 10, nullptr, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST(EngineSnapshot, ReplacingAppsKeepsInFlightResultsAlive) {
    spot::interop::Engine engine;
    auto old_title = std::make_shared<std::string>("Retired application");
    const spot_item old_item = MakeItem(1, old_title->c_str(), "C:/old.exe");
    ASSERT_EQ(engine.replace({&old_item, 1}, old_title), SPOT_OK);
    old_title.reset();

    spot::interop::ResultList old_results;
    ASSERT_EQ(engine.search("retired", kNow, 10, nullptr, old_results), SPOT_OK);
    ASSERT_EQ(old_results.size(), 1u);
    const spot_item new_item = MakeItem(2, "Replacement", "C:/new.exe");
    ASSERT_EQ(engine.replace({&new_item, 1}, {}), SPOT_OK);

    EXPECT_EQ(spot::interop::View(old_results.data()[0].title), "Retired application");
    spot::interop::ResultList current_results;
    ASSERT_EQ(engine.search("retired", kNow, 10, nullptr, current_results), SPOT_OK);
    EXPECT_TRUE(current_results.empty());
    ASSERT_EQ(engine.search("replacement", kNow, 10, nullptr, current_results), SPOT_OK);
    ASSERT_EQ(current_results.size(), 1u);
    EXPECT_EQ(current_results.data()[0].id, 2u);
}
