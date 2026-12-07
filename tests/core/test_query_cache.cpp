#include <gtest/gtest.h>

#include "spot/cache/query_cache.h"

namespace {

constexpr std::uint64_t kNow = 1'700'000'000ull;

spot_cache_hit MakeHit(std::uint64_t id, std::uint32_t use_count)
{
    spot_cache_hit hit{};
    hit.id = id;
    hit.kind = SPOT_ITEM_APP;
    hit.title = spot_str_from_cstr("Visual Studio Code");
    hit.subtitle = spot_str_from_cstr("C:/Tools");
    hit.target = spot_str_from_cstr("C:/Tools/Code.exe");
    hit.use_count = use_count;
    hit.last_used_unix = kNow;
    return hit;
}

} // namespace

class QueryCacheTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        cache = spot_query_cache_create(2);
        ASSERT_NE(cache, nullptr);
        spot_result_list_init(&results);
    }

    void TearDown() override
    {
        spot_result_list_free(&results);
        spot_query_cache_destroy(cache);
    }

    spot_query_cache *cache = nullptr;
    spot_result_list results{};
};

TEST_F(QueryCacheTest, RecordThenLookupReturnsCachedEntry)
{
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("code"), &hit, kNow), SPOT_OK);
    EXPECT_EQ(spot_query_cache_size(cache), 1u);

    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("CODE"), 5, kNow, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 7u);
    EXPECT_EQ(results.items[0].source, SPOT_SOURCE_CACHE);
}

TEST_F(QueryCacheTest, LookupIsCaseInsensitive)
{
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("Code"), &hit, kNow), SPOT_OK);

    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("cOdE"), 5, kNow, &results), SPOT_OK);
    EXPECT_EQ(results.count, 1u);
}

TEST_F(QueryCacheTest, MissingQueryReturnsEmptyList)
{
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("nothing"), 5, kNow, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST_F(QueryCacheTest, RepeatedRecordIncrementsUsage)
{
    const spot_cache_hit hit = MakeHit(7, 0);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("code"), &hit, kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("code"), &hit, kNow + 10), SPOT_OK);

    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("code"), 5, kNow + 10, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);

    const std::uint32_t first_score = results.items[0].score;
    spot_result_list_clear(&results);

    for (int i = 0; i < 10; ++i) {
        ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("code"), &hit, kNow + 20), SPOT_OK);
    }
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("code"), 5, kNow + 20, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_GT(results.items[0].score, first_score);
}

TEST_F(QueryCacheTest, LruEvictsOldestQuery)
{
    const spot_cache_hit hit = MakeHit(1, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("one"), &hit, kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("two"), &hit, kNow + 10), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("three"), &hit, kNow + 20), SPOT_OK);

    EXPECT_LE(spot_query_cache_size(cache), 2u);

    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("one"), 5, kNow + 30, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST_F(QueryCacheTest, PruneRemovesStaleQueries)
{
    const spot_cache_hit hit = MakeHit(1, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("stale"), &hit, kNow), SPOT_OK);

    EXPECT_EQ(spot_query_cache_prune(cache, kNow + 7200, 3600), 1u);
    EXPECT_EQ(spot_query_cache_size(cache), 0u);
}

TEST_F(QueryCacheTest, RejectsEmptyQueryOrZeroId)
{
    const spot_cache_hit valid = MakeHit(1, 1);
    spot_cache_hit invalid = MakeHit(0, 1);

    EXPECT_EQ(spot_query_cache_record(cache, spot_str_empty(), &valid, kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("code"), &invalid, kNow),
              SPOT_ERR_INVALID_ARGUMENT);
}
