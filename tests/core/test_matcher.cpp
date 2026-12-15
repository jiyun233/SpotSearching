#include <gtest/gtest.h>

#include "spot/search/matcher.h"

namespace {

spot_match Match(const char* query, const char* candidate) {
    spot_match result{};
    const spot_status status = spot_matcher_match(spot_str_from_cstr(query), spot_str_from_cstr(candidate), &result);
    EXPECT_EQ(status, SPOT_OK);
    return result;
}

} // namespace

TEST(Matcher, ExactMatchIsCaseInsensitive) {
    const spot_match match = Match("code", "Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_EXACT);
    EXPECT_EQ(match.quality, SPOT_MATCH_QUALITY_MAX);
}

TEST(Matcher, PrefixOutranksWordPrefix) {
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

TEST(Matcher, AcronymMatchesWordInitials) {
    const spot_match match = Match("vsc", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_ACRONYM);
    EXPECT_GE(match.quality, 600);
    EXPECT_LE(match.quality, 640);
}

TEST(Matcher, SubstringMatchesInsideWord) {
    const spot_match match = Match("tudio", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_SUBSTRING);
    EXPECT_GE(match.quality, 450);
    EXPECT_LE(match.quality, 520);
}

TEST(Matcher, FuzzyMatchesSubsequence) {
    const spot_match match = Match("vsl", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_FUZZY);
    EXPECT_GE(match.quality, 300);
    EXPECT_LE(match.quality, 400);
}

TEST(Matcher, NoMatchWhenCharactersAreMissing) {
    const spot_match match = Match("zzzz", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_NONE);
}

TEST(Matcher, EmptyQueryNeverMatches) {
    const spot_match match = Match("", "Visual Studio Code");
    EXPECT_EQ(match.kind, SPOT_MATCH_NONE);
}

TEST(Matcher, HandlesUtf8WithoutBreakingCodepoints) {
    const spot_match prefix = Match("微信", "微信 客户端");
    EXPECT_EQ(prefix.kind, SPOT_MATCH_PREFIX);

    const spot_match substring = Match("信", "微信");
    EXPECT_EQ(substring.kind, SPOT_MATCH_SUBSTRING);
    EXPECT_EQ(substring.start, 3u); /* "微" 占 3 字节 */
    EXPECT_EQ(substring.length, 3u);
}

TEST(Matcher, QualityStaysInDeclaredBands) {
    const char* queries[] = {"v", "vi", "code", "cde", "xyz", "visual studio"};
    const char* candidates[] = {"Visual Studio Code", "Code", "Visual Studio"};

    for (const char* query : queries) {
        for (const char* candidate : candidates) {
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

TEST(Matcher, UnicodeCaseFoldingCoversNonAsciiScripts) {
    const spot_match accented = Match("\xC3\xA9"
                                      "clair",
                                      "\xC3\x89"
                                      "clair");
    EXPECT_EQ(accented.kind, SPOT_MATCH_EXACT);
    EXPECT_EQ(accented.quality, 1000);
    EXPECT_EQ(accented.length, 7u);

    const spot_match cyrillic =
        Match("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", "\xD0\x9F\xD0\xA0\xD0\x98\xD0\x92\xD0\x95\xD0\xA2");
    EXPECT_EQ(cyrillic.kind, SPOT_MATCH_EXACT);

    const spot_match greek = Match("\xCE\xBF\xCE\xB4\xCE\xBF\xCF\x82", "\xCE\x9F\xCE\x94\xCE\x9F\xCE\xA3");
    EXPECT_EQ(greek.kind, SPOT_MATCH_EXACT);

    /* Kelvin 符号 U+212A（3 字节）折叠为 k：命中长度必须是候选字节数。 */
    const spot_match kelvin = Match("kelvin", "\xE2\x84\xAA"
                                              "elvin");
    EXPECT_EQ(kelvin.kind, SPOT_MATCH_EXACT);
    EXPECT_EQ(kelvin.start, 0u);
    EXPECT_EQ(kelvin.length, 8u);

    const spot_match substring = Match("elv", "\xE2\x84\xAA"
                                              "elvin");
    EXPECT_EQ(substring.kind, SPOT_MATCH_SUBSTRING);
    EXPECT_EQ(substring.start, 3u);
    EXPECT_EQ(substring.length, 3u);

    const spot_match prefix = Match("\xC3\xA9"
                                    "cl",
                                    "\xC3\x89"
                                    "clair");
    EXPECT_EQ(prefix.kind, SPOT_MATCH_PREFIX);
    EXPECT_EQ(prefix.length, 4u);
}

TEST(Matcher, PinyinMatchesFullSpellingAndInitials) {
    const spot_match full = Match("weixin", "\xE5\xBE\xAE\xE4\xBF\xA1");
    EXPECT_EQ(full.kind, SPOT_MATCH_PINYIN);
    EXPECT_GE(full.quality, 420);
    EXPECT_LE(full.quality, 440);
    EXPECT_EQ(full.start, 0u);
    EXPECT_EQ(full.length, 6u);

    const spot_match initials = Match("wx", "\xE5\xBE\xAE\xE4\xBF\xA1");
    EXPECT_EQ(initials.kind, SPOT_MATCH_PINYIN);
    EXPECT_GE(initials.quality, 420);
    EXPECT_LE(initials.quality, 440);

    const spot_match partial = Match("xin", "\xE5\xBE\xAE\xE4\xBF\xA1");
    EXPECT_EQ(partial.kind, SPOT_MATCH_PINYIN);
    EXPECT_EQ(partial.start, 3u);
    EXPECT_EQ(partial.length, 3u);

    const spot_match mixed = Match("weixin", "WeChat \xE5\xBE\xAE\xE4\xBF\xA1");
    EXPECT_EQ(mixed.kind, SPOT_MATCH_PINYIN);
    EXPECT_EQ(mixed.start, 7u);
    EXPECT_EQ(mixed.length, 6u);

    EXPECT_EQ(Match("weixin", "WeChat").kind, SPOT_MATCH_NONE);
    /* 直接命中优先级高于拼音。 */
    EXPECT_EQ(Match("\xE5\xBE\xAE", "\xE5\xBE\xAE\xE4\xBF\xA1").kind, SPOT_MATCH_PREFIX);
}

TEST(Matcher, PinyinSupportsPolyphonicReadings) {
    EXPECT_EQ(Match("chongqing", "\xE9\x87\x8D\xE5\xBA\x86").kind, SPOT_MATCH_PINYIN);
    EXPECT_EQ(Match("zhongqing", "\xE9\x87\x8D\xE5\xBA\x86").kind, SPOT_MATCH_PINYIN);
    EXPECT_EQ(Match("yinhang", "\xE9\x93\xB6\xE8\xA1\x8C").kind, SPOT_MATCH_PINYIN);
    EXPECT_EQ(Match("xing", "\xE8\xA1\x8C").kind, SPOT_MATCH_PINYIN);
    EXPECT_EQ(Match("ditu", "\xE5\x9C\xB0\xE5\x9B\xBE").kind, SPOT_MATCH_PINYIN);
    EXPECT_EQ(Match("lvse", "\xE7\xBB\xBF\xE8\x89\xB2").kind, SPOT_MATCH_PINYIN);
}

TEST(Matcher, PinyinQualityStaysInDeclaredBand) {
    const char* queries[] = {"w", "we", "weixin", "wx", "xin", "wix", "chongqing"};
    const char* candidates[] = {"\xE5\xBE\xAE\xE4\xBF\xA1", "\xE9\x87\x8D\xE5\xBA\x86"};

    for (const char* query : queries) {
        for (const char* candidate : candidates) {
            const spot_match match = Match(query, candidate);
            if (match.kind == SPOT_MATCH_PINYIN) {
                EXPECT_GE(match.quality, 420u);
                EXPECT_LE(match.quality, 440u);
            }
        }
    }
}
