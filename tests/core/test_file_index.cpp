#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "spot/core/interop.hpp"
#include "spot/search/scorer.h"

namespace {
using Index = spot::interop::FileIndex;

spot_status Add(Index& index, std::uint64_t id, std::uint32_t parent, std::string_view name,
                spot_item_kind kind = SPOT_ITEM_FILE) {
    const spot_file_entry entry{id, parent, kind, spot::interop::View(name), {}};
    return index.add(entry);
}

std::vector<spot_file_match> Search(const Index& index, std::string_view query, std::size_t limit = 20) {
    std::vector<spot_file_match> matches(limit);
    std::size_t count = 0;
    EXPECT_EQ(index.search(query, matches, count), SPOT_OK);
    matches.resize(count);
    return matches;
}

TEST(FileIndex, OwnsStringsAndBuildsOnlyValidTrees) {
    Index index;
    EXPECT_EQ(Add(index, 1, 0, "bad"), SPOT_ERR_INVALID_ARGUMENT);
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test\\", SPOT_ITEM_FOLDER), SPOT_OK);
    std::string name = "Report.txt";
    ASSERT_EQ(Add(index, 2, 0, name), SPOT_OK);
    EXPECT_EQ(Add(index, 3, 1, "invalid-parent"), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(Add(index, 3, 0, "../invalid"), SPOT_ERR_INVALID_ARGUMENT);
    name.assign("mutated");
    ASSERT_EQ(index.build(), SPOT_OK);
    EXPECT_EQ(Add(index, 3, 0, "late"), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(Search(index, "REPORT").size(), 1u);
    EXPECT_TRUE(Search(index, "mutated").empty());
    std::size_t needed = 0;
    EXPECT_EQ(index.path(1, {}, needed), SPOT_ERR_BUFFER_TOO_SMALL);
    std::vector<char> path(needed);
    ASSERT_EQ(index.path(1, path, needed), SPOT_OK);
    EXPECT_STREQ(path.data(), "C:\\Test\\Report.txt");
}

TEST(FileIndex, SupportsUnicodeSubsequenceAndMultiwordAnd) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "我的项目报告.txt"), SPOT_OK);
    ASSERT_EQ(Add(index, 3, 0, "annual project report.md"), SPOT_OK);
    ASSERT_EQ(Add(index, 4, 0, "notes.txt"), SPOT_OK);
    ASSERT_EQ(index.build(), SPOT_OK);
    const auto chinese = Search(index, "项目报告");
    ASSERT_EQ(chinese.size(), 1u);
    EXPECT_EQ(chinese[0].ordinal, 1u);
    const auto fuzzy = Search(index, "prjct");
    ASSERT_EQ(fuzzy.size(), 1u);
    EXPECT_EQ(fuzzy[0].match, SPOT_MATCH_FUZZY);
    const auto terms = Search(index, "report annual");
    ASSERT_EQ(terms.size(), 1u);
    EXPECT_EQ(terms[0].ordinal, 2u);
    EXPECT_TRUE(Search(index, "notes annual").empty());
    EXPECT_TRUE(Search(index, "\t  ").empty());
}

TEST(FileIndex, PrefixFastPathKeepsBestResultsAndStableTies) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 20, 0, "alphabet.txt"), SPOT_OK);
    ASSERT_EQ(Add(index, 7, 0, "alpha"), SPOT_OK);
    ASSERT_EQ(Add(index, 3, 0, "alpha"), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "an alpha"), SPOT_OK);
    ASSERT_EQ(index.build(), SPOT_OK);
    const auto matches = Search(index, "alpha", 2);
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(matches[0].ordinal, 3u);
    EXPECT_EQ(matches[1].ordinal, 2u);
    EXPECT_EQ(matches[0].match, SPOT_MATCH_EXACT);
}

TEST(FileIndex, CandidateFilteringAndTopKMatchExhaustiveReference) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test", SPOT_ITEM_FOLDER), SPOT_OK);
    std::vector<std::string> names;
    std::uint32_t state = 42;
    for (std::uint32_t i = 0; i < 1500; ++i) {
        std::string name;
        for (std::size_t n = 0; n < 12; ++n) {
            state = state * 1664525u + 1013904223u;
            name.push_back("abcde _-"[(state >> 16u) % 8u]);
        }
        names.push_back(name);
        ASSERT_EQ(Add(index, i + 2u, 0, name), SPOT_OK);
    }
    ASSERT_EQ(index.build(), SPOT_OK);
    for (const auto query : {"a", "ab", "ba", "aab", "edc", "bbb", "-a", "cde", "e_a", "AB", "A-B"}) {
        std::vector<spot_file_match> expected;
        for (std::uint32_t i = 0; i < names.size(); ++i) {
            spot_match match{};
            spot_matcher_match(spot::interop::View(query), spot::interop::View(names[i]), &match);
            if (match.kind != SPOT_MATCH_NONE) {
                const spot_score_input score{match.quality, 0, 0, SPOT_SOURCE_INDEX, 0};
                expected.push_back({i + 1, match.kind, match.quality, spot_scorer_score(&score, 0)});
            }
        }
        std::sort(expected.begin(), expected.end(), [](const auto& a, const auto& b) {
            return a.score != b.score ? a.score > b.score : a.ordinal < b.ordinal;
        });
        for (const std::size_t limit : {13u, 1501u}) {
            const auto actual = Search(index, query, limit);
            ASSERT_EQ(actual.size(), std::min(expected.size(), limit)) << query;
            for (std::size_t i = 0; i < actual.size(); ++i) {
                EXPECT_EQ(actual[i].ordinal, expected[i].ordinal) << query;
                EXPECT_EQ(actual[i].score, expected[i].score) << query;
                EXPECT_EQ(actual[i].match, expected[i].match) << query;
            }
        }
    }
}

TEST(FileIndex, CancellationHasNoPartialResultsAndBuildCanRetry) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "abc"), SPOT_OK);
    spot::interop::CancelSource cancel;
    cancel.cancel();
    EXPECT_EQ(index.build(&cancel), SPOT_ERR_CANCELLED);
    ASSERT_EQ(index.build(), SPOT_OK);
    std::array<spot_file_match, 2> results{};
    std::size_t count = 99;
    EXPECT_EQ(index.search("a", results, count, &cancel), SPOT_ERR_CANCELLED);
    EXPECT_EQ(count, 0u);
}

TEST(FileIndex, MatchesPathComponentsAcrossTerms) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\UniqueRootXYZ", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "Projects", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 3, 1, "Reports 2024", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 4, 2, "budget.txt"), SPOT_OK);
    ASSERT_EQ(Add(index, 5, 0, "notes.txt"), SPOT_OK);
    ASSERT_EQ(index.build(), SPOT_OK);

    const auto cross = Search(index, "projects budget");
    ASSERT_FALSE(cross.empty());
    EXPECT_EQ(cross[0].ordinal, 3u);

    const auto by_folder = Search(index, "reports");
    ASSERT_FALSE(by_folder.empty());
    bool saw_path_match = false;
    for (const auto& match : by_folder) {
        if (match.ordinal == 3u) {
            saw_path_match = true;
            EXPECT_LE(match.quality, 750u);
        }
    }
    EXPECT_TRUE(saw_path_match);

    /* The root row (full path) is never a searchable path component. */
    EXPECT_TRUE(Search(index, "uniqueroot").empty());
    EXPECT_TRUE(Search(index, "notes budget").empty());
}

TEST(FileIndex, PathMatchesRankBelowFilenameMatches) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "docs", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 3, 1, "budget.txt"), SPOT_OK);
    ASSERT_EQ(index.build(), SPOT_OK);

    const auto matches = Search(index, "docs");
    ASSERT_EQ(matches.size(), 2u);
    EXPECT_EQ(matches[0].ordinal, 1u);
    EXPECT_EQ(matches[0].match, SPOT_MATCH_EXACT);
    EXPECT_EQ(matches[1].ordinal, 2u);
    EXPECT_LT(matches[1].quality, matches[0].quality);
    EXPECT_LE(matches[1].quality, 750u);
}

TEST(FileIndex, PrefixFastPathCanSkipLowerQualityPathMatches) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "target-folder", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 3, 1, "inside.txt"), SPOT_OK);
    std::uint64_t id = 100;
    for (std::uint32_t i = 0; i < 5; ++i) {
        ASSERT_EQ(Add(index, id++, 0, "target-" + std::to_string(i) + ".txt"), SPOT_OK);
    }
    ASSERT_EQ(index.build(), SPOT_OK);

    const auto limited = Search(index, "target", 5);
    ASSERT_EQ(limited.size(), 5u);
    for (const auto& match : limited) {
        EXPECT_TRUE(match.ordinal == 1u || match.ordinal >= 3u)
            << "path-only matches must not displace filename prefix matches";
        EXPECT_GE(match.quality, 800u);
    }
}

TEST(FileIndex, SnapshotRoundTripAndCorruptionPreserveLoadedIndex) {
    const auto path = std::filesystem::temp_directory_path() / "spot-file-index-unit-test.db";
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C:\\Test", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "报告.txt"), SPOT_OK);
    ASSERT_EQ(index.build(), SPOT_OK);
    ASSERT_EQ(index.save(path.string()), SPOT_OK);
    Index loaded;
    ASSERT_EQ(loaded.load(path.string()), SPOT_OK);
    EXPECT_EQ(Search(loaded, "报告").size(), 1u);
    {
        std::ofstream corrupt(path, std::ios::binary | std::ios::trunc);
        corrupt << "corrupt";
    }
    EXPECT_EQ(loaded.load(path.string()), SPOT_ERR_PARSE);
    EXPECT_EQ(Search(loaded, "报告").size(), 1u);
    std::error_code error;
    std::filesystem::remove(path, error);
}

TEST(FileIndex, PinyinAndUnicodeFoldSearch) {
    Index index;
    ASSERT_EQ(Add(index, 1, SPOT_FILE_NO_PARENT, "C://Test", SPOT_ITEM_FOLDER), SPOT_OK);
    ASSERT_EQ(Add(index, 2, 0, "\xE5\xBE\xAE\xE4\xBF\xA1.txt"), SPOT_OK);
    ASSERT_EQ(Add(index, 3, 0, "\xE9\x87\x8D\xE5\xBA\x86\xE7\x81\xAB\xE9\x94\x85.txt"), SPOT_OK);
    ASSERT_EQ(Add(index, 4, 0,
                  "\xC3\x89"
                  "clair.txt"),
              SPOT_OK);
    ASSERT_EQ(index.build(), SPOT_OK);

    const auto full = Search(index, "weixin");
    ASSERT_EQ(full.size(), 1u);
    EXPECT_EQ(full[0].ordinal, 1u);
    EXPECT_EQ(full[0].match, SPOT_MATCH_PINYIN);
    const auto initials = Search(index, "wx");
    ASSERT_EQ(initials.size(), 1u);
    EXPECT_EQ(initials[0].ordinal, 1u);
    const auto polyphone = Search(index, "chongqing");
    ASSERT_EQ(polyphone.size(), 1u);
    EXPECT_EQ(polyphone[0].ordinal, 2u);
    const auto accented = Search(index, "\xC3\x89"
                                        "CLAIR");
    ASSERT_EQ(accented.size(), 1u);
    EXPECT_EQ(accented[0].ordinal, 3u);
    EXPECT_EQ(accented[0].match, SPOT_MATCH_PREFIX);
}

} // namespace
