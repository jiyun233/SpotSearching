#include <gtest/gtest.h>

#include "spot/search/matcher.h"

namespace {

spot_match Match(const char *query, const char *candidate)
{
    spot_match result{};
    const spot_status status = spot_matcher_match(spot_str_from_cstr(query),
                                                  spot_str_from_cstr(candidate),
                                                  &result);
    EXPECT_EQ(status, SPOT_OK);
    return result;
}

} // namespace

TEST(Matcher, ExactMatchIsCaseInsensitive)
{
    const spot_match match = Match("code", "Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_EXACT);
    EXPECT_EQ(match.quality, SPOT_MATCH_QUALITY_MAX);
}

TEST(Matcher, PrefixOutranksWordPrefix)
{
    const spot_match prefix = Match("vis", "Visual Studio Code");
    const spot_match word_prefix = Match("studio", "Visual Studio Code");

    EXPECT_EQ(prefix.kind, SPOT_MATCH_PREFIX);
    EXPECT_EQ(word_prefix.kind, SPOT_MATCH_WORD_PREFIX);
    EXPECT_GE(prefix.quality, 800);
    EXPECT_LE(prefix.quality, 880);
    EXPECT_GE(word_prefix.quality, 700);
    EXPECT_LE(word_prefix.quality, 750);
    EXPECT_GT(prefix.quality, word_prefix.quality);
}

TEST(Matcher, AcronymMatchesWordInitials)
{
    const spot_match match = Match("vsc", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_ACRONYM);
    EXPECT_GE(match.quality, 600);
    EXPECT_LE(match.quality, 640);
}

TEST(Matcher, SubstringMatchesInsideWord)
{
    const spot_match match = Match("tudio", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_SUBSTRING);
    EXPECT_GE(match.quality, 450);
    EXPECT_LE(match.quality, 520);
}

TEST(Matcher, FuzzyMatchesSubsequence)
{
    const spot_match match = Match("vsl", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_FUZZY);
    EXPECT_GE(match.quality, 300);
    EXPECT_LE(match.quality, 400);
}

TEST(Matcher, NoMatchWhenCharactersAreMissing)
{
    const spot_match match = Match("zzzz", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_NONE);
}

TEST(Matcher, EmptyQueryNeverMatches)
{
    const spot_match match = Match("", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_NONE);
}

TEST(Matcher, HandlesUtf8WithoutBreakingCodepoints)
{
    const spot_match prefix = Match("微信", "微信 客户端");
    EXPECT_EQ(prefix.kind, SPOT_MATCH_PREFIX);

    const spot_match substring = Match("信", "微信");
    EXPECT_EQ(substring.kind, SPOT_MATCH_SUBSTRING);
    EXPECT_EQ(substring.start, 3u); /* "微" 占 3 字节 */
    EXPECT_EQ(substring.length, 3u);
}

TEST(Matcher, QualityStaysInDeclaredBands)
{
    const char *queries[] = {"v", "vi", "code", "cde", "xyz", "visual studio"};
    const char *candidates[] = {"Visual Studio Code", "Code", "Visual Studio"};

    for (const char *query : queries) {
        for (const char *candidate : candidates) {
            const spot_match match = Match(query, candidate);
            EXPECT_LE(match.quality, SPOT_MATCH_QUALITY_MAX);
            if (match.kind == SPOT_MATCH_PREFIX) {
                EXPECT_GE(match.quality, 800);
                EXPECT_LE(match.quality, 880);
            }
            if (match.kind == SPOT_MATCH_WORD_PREFIX) {
                EXPECT_GE(match.quality, 700);
                EXPECT_LE(match.quality, 750);
            }
        }
    }
}
