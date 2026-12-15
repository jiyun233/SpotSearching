#include <gtest/gtest.h>

#include "spot/search/scorer.h"

namespace {

constexpr std::uint64_t kNow = 1'700'000'000ull;

spot_score_input MakeInput(std::uint16_t quality, std::uint32_t use_count, std::uint64_t last_used) {
    spot_score_input input{};
    input.match_quality = quality;
    input.use_count = use_count;
    input.last_used_unix = last_used;
    input.source = SPOT_SOURCE_FAST;
    input.pinned = 0;
    return input;
}

} // namespace

TEST(Scorer, MatchQualityDominatesScore) {
    spot_score_input exact_input = MakeInput(1000, 0, 0);
    spot_score_input weak_input = MakeInput(200, 0, 0);

    const std::uint32_t exact = spot_scorer_score(&exact_input, kNow);
    const std::uint32_t weak = spot_scorer_score(&weak_input, kNow);

    EXPECT_EQ(exact, SPOT_SCORE_WEIGHT_MATCH + 24u);
    EXPECT_GT(exact, weak);
}

TEST(Scorer, RecencyIsSegmented) {
    spot_score_input fresh = MakeInput(500, 0, kNow);
    spot_score_input week_old = MakeInput(500, 0, kNow - 3u * 86400u);
    spot_score_input year_old = MakeInput(500, 0, kNow - 400u * 86400u);
    spot_score_input never = MakeInput(500, 0, 0);

    EXPECT_GT(spot_scorer_score(&fresh, kNow), spot_scorer_score(&week_old, kNow));
    EXPECT_GT(spot_scorer_score(&week_old, kNow), spot_scorer_score(&year_old, kNow));
    EXPECT_EQ(spot_scorer_score(&never, kNow), spot_scorer_score(&year_old, kNow));
}

TEST(Scorer, FrequencySaturates) {
    spot_score_input many = MakeInput(500, 1000, 0);
    spot_score_input saturated = MakeInput(500, SPOT_SCORE_FREQUENCY_SATURATION, 0);
    spot_score_input none = MakeInput(500, 0, 0);

    EXPECT_EQ(spot_scorer_score(&many, kNow), spot_scorer_score(&saturated, kNow));
    EXPECT_GT(spot_scorer_score(&saturated, kNow), spot_scorer_score(&none, kNow));
}

TEST(Scorer, SourceRankingPrefersFasterLayers) {
    spot_score_input cache = MakeInput(500, 0, 0);
    spot_score_input fast = MakeInput(500, 0, 0);
    spot_score_input deep = MakeInput(500, 0, 0);

    cache.source = SPOT_SOURCE_CACHE;
    fast.source = SPOT_SOURCE_FAST;
    deep.source = SPOT_SOURCE_DEEP;
    spot_score_input web = MakeInput(500, 0, 0);
    web.source = SPOT_SOURCE_WEB;

    EXPECT_GT(spot_scorer_score(&cache, kNow), spot_scorer_score(&fast, kNow));
    EXPECT_GT(spot_scorer_score(&fast, kNow), spot_scorer_score(&web, kNow));
    EXPECT_GT(spot_scorer_score(&web, kNow), spot_scorer_score(&deep, kNow));
}

TEST(Scorer, PinnedAlwaysOutranksUnpinnedMaximum) {
    spot_score_input best_unpinned = MakeInput(1000, SPOT_SCORE_FREQUENCY_SATURATION, kNow);
    best_unpinned.source = SPOT_SOURCE_CACHE;

    spot_score_input worst_pinned = MakeInput(0, 0, 0);
    worst_pinned.source = SPOT_SOURCE_DEEP;
    worst_pinned.pinned = 1;

    EXPECT_GT(spot_scorer_score(&worst_pinned, kNow), spot_scorer_score(&best_unpinned, kNow));
}

TEST(Scorer, NullInputScoresZero) {
    EXPECT_EQ(spot_scorer_score(nullptr, kNow), 0u);
}
