#include <gtest/gtest.h>

#include "spot/search/result.h"

namespace {

spot_result MakeResult(std::uint64_t id, std::uint32_t score) {
    spot_result result{};
    result.id = id;
    result.kind = SPOT_ITEM_APP;
    result.source = SPOT_SOURCE_FAST;
    result.match = SPOT_MATCH_PREFIX;
    result.score = score;
    result.title = spot_str_from_cstr("title");
    return result;
}

} // namespace

TEST(ResultList, PushGrowsWithoutLosingOrder) {
    spot_result_list list;
    spot_result_list_init(&list);

    for (std::uint64_t i = 1; i <= 100; ++i) {
        const spot_result result = MakeResult(i, static_cast<std::uint32_t>(i));
        ASSERT_EQ(spot_result_list_push(&list, &result), SPOT_OK);
    }

    ASSERT_EQ(list.count, 100u);
    EXPECT_EQ(list.items[0].id, 1u);
    EXPECT_EQ(list.items[99].id, 100u);

    spot_result_list_free(&list);
}

TEST(ResultList, SortIsStableAndDeterministic) {
    spot_result_list list;
    spot_result_list_init(&list);

    /* 同分条目按 id 升序，保证每次查询顺序一致。 */
    const std::uint64_t ids[] = {5, 3, 9, 1};
    for (std::uint64_t id : ids) {
        spot_result result = MakeResult(id, 10);
        ASSERT_EQ(spot_result_list_push(&list, &result), SPOT_OK);
    }
    spot_result fine = MakeResult(7, 20);
    ASSERT_EQ(spot_result_list_push(&list, &fine), SPOT_OK);

    spot_result_list_sort_by_score(&list);

    ASSERT_EQ(list.count, 5u);
    EXPECT_EQ(list.items[0].id, 7u);
    EXPECT_EQ(list.items[1].id, 1u);
    EXPECT_EQ(list.items[2].id, 3u);
    EXPECT_EQ(list.items[3].id, 5u);
    EXPECT_EQ(list.items[4].id, 9u);

    spot_result_list_free(&list);
}

TEST(ResultList, DedupKeepsHighestScore) {
    spot_result_list list;
    spot_result_list_init(&list);

    spot_result low = MakeResult(42, 100);
    spot_result high = MakeResult(42, 900);
    spot_result other = MakeResult(43, 500);
    ASSERT_EQ(spot_result_list_push(&list, &low), SPOT_OK);
    ASSERT_EQ(spot_result_list_push(&list, &high), SPOT_OK);
    ASSERT_EQ(spot_result_list_push(&list, &other), SPOT_OK);

    const std::size_t removed = spot_result_list_dedup_by_id(&list);

    EXPECT_EQ(removed, 1u);
    ASSERT_EQ(list.count, 2u);
    EXPECT_EQ(list.items[0].id, 42u);
    EXPECT_EQ(list.items[0].score, 900u);
    EXPECT_EQ(list.items[1].id, 43u);

    spot_result_list_free(&list);
}

TEST(ResultList, TruncateKeepsTopItems) {
    spot_result_list list;
    spot_result_list_init(&list);

    for (std::uint64_t i = 1; i <= 10; ++i) {
        spot_result result = MakeResult(i, static_cast<std::uint32_t>(100 - i));
        ASSERT_EQ(spot_result_list_push(&list, &result), SPOT_OK);
    }
    spot_result_list_sort_by_score(&list);
    spot_result_list_truncate(&list, 3);

    ASSERT_EQ(list.count, 3u);
    EXPECT_EQ(list.items[0].id, 1u);
    EXPECT_EQ(list.items[2].id, 3u);

    spot_result_list_free(&list);
}

TEST(ResultList, PushRejectsNullArguments) {
    spot_result_list list;
    spot_result_list_init(&list);

    EXPECT_EQ(spot_result_list_push(&list, nullptr), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_result_list_push(nullptr, nullptr), SPOT_ERR_INVALID_ARGUMENT);
}
