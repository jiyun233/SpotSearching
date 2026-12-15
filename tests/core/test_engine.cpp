#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "spot/core/interop.hpp"
#include "spot/search/engine.h"
#include "spot/search/matcher.h"
#include "spot/search/scorer.h"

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

TEST_F(EngineTest, PinyinAndUnicodeFoldSearch) {
    const spot_item weixin = MakeItem(1, "\xE5\xBE\xAE\xE4\xBF\xA1", "C:/Apps/wechat.exe");
    const spot_item eclair = MakeItem(2,
                                      "\xC3\x89"
                                      "clair",
                                      "C:/Apps/eclair.exe");
    ASSERT_EQ(spot_fast_engine_add(engine, &weixin), SPOT_OK);
    ASSERT_EQ(spot_fast_engine_add(engine, &eclair), SPOT_OK);

    spot_result_list_clear(&results);
    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("weixin"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 1u);
    EXPECT_EQ(results.items[0].match, SPOT_MATCH_PINYIN);

    spot_result_list_clear(&results);
    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("wx"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 1u);

    spot_result_list_clear(&results);
    ASSERT_EQ(spot_fast_engine_search(engine,
                                      spot_str_from_cstr("\xC3\xA9"
                                                         "clair"),
                                      kNow, 10, nullptr, &results),
              SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 2u);
    EXPECT_EQ(results.items[0].match, SPOT_MATCH_EXACT);
}

namespace {

struct ExpectedMatch {
    std::uint64_t id = 0;
    std::uint32_t score = 0;
    spot_match_kind kind = SPOT_MATCH_NONE;
};

std::vector<ExpectedMatch> BruteForce(const std::vector<spot_item>& items, const char* query, std::size_t limit) {
    const spot_str q = spot_str_from_cstr(query);
    std::vector<ExpectedMatch> out;
    struct Probe {
        spot_str text;
        std::uint32_t weight;
    };
    for (const spot_item& item : items) {
        const Probe probes[] = {
            {item.title, 100u},
            {item.keywords, 95u},
            {item.subtitle, 90u},
            {item.target, 85u},
        };
        std::uint16_t best = 0;
        spot_match_kind kind = SPOT_MATCH_NONE;
        for (const Probe& probe : probes) {
            if (spot_str_is_empty(probe.text)) {
                continue;
            }
            spot_match match{};
            if (spot_matcher_match(q, probe.text, &match) != SPOT_OK || match.kind == SPOT_MATCH_NONE) {
                continue;
            }
            const std::uint32_t weighted = static_cast<std::uint32_t>(match.quality) * probe.weight / 100u;
            if (weighted > best) {
                best = static_cast<std::uint16_t>(weighted);
                kind = match.kind;
            }
        }
        if (best == 0) {
            continue;
        }
        spot_score_input input{};
        input.match_quality = best;
        input.use_count = item.use_count;
        input.last_used_unix = item.last_used_unix;
        input.source = SPOT_SOURCE_FAST;
        input.pinned = item.pinned;
        out.push_back({item.id, spot_scorer_score(&input, kNow), kind});
    }
    std::sort(out.begin(), out.end(), [](const ExpectedMatch& left, const ExpectedMatch& right) {
        return left.score != right.score ? left.score > right.score : left.id < right.id;
    });
    if (out.size() > limit) {
        out.resize(limit);
    }
    return out;
}

} // namespace

TEST_F(EngineTest, LargeIndexMatchesBruteForceAndTracksMutations) {
    std::vector<spot_item> items;
    std::vector<std::string> titles;
    std::vector<std::string> keywords;
    std::vector<std::string> subtitles;
    std::vector<std::string> targets;
    titles.reserve(320);
    keywords.reserve(320);
    subtitles.reserve(320);
    targets.reserve(320);
    const char* chinese_titles[] = {"\xE5\xBE\xAE\xE4\xBF\xA1", "\xE9\x87\x8D\xE5\xBA\x86\xE7\x81\xAB\xE9\x94\x85",
                                    "\xE5\x9C\xB0\xE5\x9B\xBE", "\xE7\xBB\xBF\xE8\x89\xB2",
                                    "\xE9\x93\xB6\xE8\xA1\x8C", "\xE9\x9F\xB3\xE4\xB9\x90"};
    for (std::uint64_t i = 1; i <= 300; ++i) {
        char title[64];
        char keyword[64];
        char subtitle[64];
        if (i % 10 == 0) {
            snprintf(title, sizeof(title), "%s %llu", chinese_titles[(i / 10) % 6], static_cast<unsigned long long>(i));
        } else {
            snprintf(title, sizeof(title), "App %03llu", static_cast<unsigned long long>(i));
        }
        snprintf(keyword, sizeof(keyword), "alias%03llu", static_cast<unsigned long long>(i));
        snprintf(subtitle, sizeof(subtitle), "sub %03llu", static_cast<unsigned long long>(i));
        titles.emplace_back(title);
        keywords.emplace_back(keyword);
        subtitles.emplace_back(subtitle);
        targets.push_back("C:/Tools/AppTools.exe");

        spot_item item{};
        item.id = i;
        item.kind = SPOT_ITEM_APP;
        item.title = spot_str_from_cstr(titles.back().c_str());
        item.subtitle = spot_str_from_cstr(subtitles.back().c_str());
        item.target = spot_str_from_cstr(targets.back().c_str());
        item.keywords = spot_str_from_cstr(keywords.back().c_str());
        item.use_count = static_cast<std::uint32_t>(i % 7);
        item.last_used_unix = kNow - i * 60;
        item.pinned = 0;
        items.push_back(item);
        EXPECT_EQ(spot_fast_engine_add(engine, &item), SPOT_OK);
    }
    EXPECT_TRUE(spot_fast_engine_index_active(engine));

    const char* queries[] = {"app",  "app 1", "alias250", "weixin",  "wx",       "chongqing",
                             "ditu", "lvse",  "yinhang",  "sub 045", "AppTools", "app315"};
    for (const char* query : queries) {
        spot_result_list_clear(&results);
        ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr(query), kNow, 50, nullptr, &results), SPOT_OK);
        const auto expected = BruteForce(items, query, 50);
        ASSERT_EQ(results.count, expected.size()) << query;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_EQ(results.items[i].id, expected[i].id) << query;
            EXPECT_EQ(results.items[i].score, expected[i].score) << query;
            EXPECT_EQ(results.items[i].match, expected[i].kind) << query;
        }
    }

    /* 删除并新增后（swap-last + 增量索引 + 重建）结果仍与暴力枚举一致。 */
    ASSERT_EQ(spot_fast_engine_remove(engine, 100), SPOT_OK);
    ASSERT_EQ(spot_fast_engine_remove(engine, 300), SPOT_OK);
    items.erase(std::remove_if(items.begin(), items.end(),
                               [](const spot_item& item) { return item.id == 100 || item.id == 300; }),
                items.end());
    std::string extra_title = "\xE5\xBE\xAE\xE4\xBF\xA1 Pro";
    std::string extra_keyword = "wxpro";
    std::string extra_subtitle = "extra";
    std::string extra_target = "C:/Tools/wechat.exe";
    spot_item extra{};
    extra.id = 301;
    extra.kind = SPOT_ITEM_APP;
    extra.title = spot_str_from_cstr(extra_title.c_str());
    extra.keywords = spot_str_from_cstr(extra_keyword.c_str());
    extra.subtitle = spot_str_from_cstr(extra_subtitle.c_str());
    extra.target = spot_str_from_cstr(extra_target.c_str());
    ASSERT_EQ(spot_fast_engine_add(engine, &extra), SPOT_OK);
    items.push_back(extra);
    EXPECT_TRUE(spot_fast_engine_index_active(engine));

    for (const char* query : {"weixin", "wx", "wxpro", "app 100", "alias250", "app300"}) {
        spot_result_list_clear(&results);
        ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr(query), kNow, 50, nullptr, &results), SPOT_OK);
        const auto expected = BruteForce(items, query, 50);
        ASSERT_EQ(results.count, expected.size()) << query;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_EQ(results.items[i].id, expected[i].id) << query;
            EXPECT_EQ(results.items[i].score, expected[i].score) << query;
        }
    }

    /* 取消在索引路径同样生效。 */
    spot_cancel_source* cancel = spot_cancel_source_create();
    spot_cancel_source_cancel(cancel);
    spot_result_list_clear(&results);
    EXPECT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("app"), kNow, 10, cancel, &results),
              SPOT_ERR_CANCELLED);
    EXPECT_EQ(results.count, 0u);
    spot_cancel_source_release(cancel);

    /* 删除到低于阈值后释放倒排索引并回退线性扫描，结果仍正确。 */
    for (std::uint64_t id = 1; id <= 55; ++id) {
        ASSERT_EQ(spot_fast_engine_remove(engine, id), SPOT_OK);
    }
    items.erase(std::remove_if(items.begin(), items.end(), [](const spot_item& item) { return item.id <= 55; }),
                items.end());
    EXPECT_EQ(spot_fast_engine_size(engine), items.size());
    EXPECT_LT(spot_fast_engine_size(engine), SPOT_FAST_ENGINE_INDEX_THRESHOLD);
    EXPECT_FALSE(spot_fast_engine_index_active(engine));

    spot_result_list_clear(&results);
    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("app 110"), kNow, 50, nullptr, &results), SPOT_OK);
    const auto expected = BruteForce(items, "app 110", 50);
    ASSERT_EQ(results.count, expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(results.items[i].id, expected[i].id);
    }
    spot_result_list_clear(&results);
    ASSERT_EQ(spot_fast_engine_search(engine, spot_str_from_cstr("weixin"), kNow, 50, nullptr, &results), SPOT_OK);
    EXPECT_GE(results.count, 1u);
}
