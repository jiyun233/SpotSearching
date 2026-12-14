#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "spot/platform/file_catalog.h"
#include "spot/platform/windows_search.h"
#include "spot/services/windows_search_source.h"

namespace {
using spot::interop::CancelSource;
using spot::platform::BuildWindowsSearchSql;
using spot::platform::EscapeWindowsSearchLikePattern;
using spot::platform::MakeWindowsSearchHit;
using spot::platform::SearchWindowsIndex;
using spot::platform::WindowsSearchHit;
using spot::platform::WindowsSearchRow;
using spot::services::MakeWindowsSearchItem;
using spot::services::SearchItem;
using spot::services::WindowsSearchSource;

TEST(WindowsSearchSql, BuildsSafeSubstringQuery) {
    EXPECT_EQ(BuildWindowsSearchSql(L"report", 5),
              L"SELECT TOP 5 System.ItemPathDisplay, System.ItemNameDisplay, System.Size, System.DateModified, "
              L"System.FileAttributes FROM SystemIndex WHERE SCOPE='file:' AND System.ItemNameDisplay LIKE '%report%'");
}

TEST(WindowsSearchSql, EscapesLikeWildcardsAndDoublesQuotes) {
    EXPECT_EQ(EscapeWindowsSearchLikePattern(L"100%_a[b]"), L"100[%][_]a[[]b]");
    const std::wstring injected = BuildWindowsSearchSql(L"x' OR '1'='1", 3);
    EXPECT_TRUE(injected.starts_with(L"SELECT TOP 3 "));
    EXPECT_NE(injected.find(L"LIKE '%x'' OR ''1''=''1%'"), std::wstring::npos);
}

TEST(WindowsSearchSql, DropsNulTrimsWhitespaceAndRejectsEmptyInput) {
    EXPECT_TRUE(BuildWindowsSearchSql(L"", 5).empty());
    EXPECT_TRUE(BuildWindowsSearchSql(L" \t\r\n", 5).empty());
    EXPECT_TRUE(BuildWindowsSearchSql(std::wstring_view{L"\0\0", 2}, 5).empty());
    EXPECT_TRUE(BuildWindowsSearchSql(L"report", 0).empty());

    const std::wstring with_nul = BuildWindowsSearchSql(std::wstring_view{L"re\0port", 7}, 2);
    EXPECT_NE(with_nul.find(L"LIKE '%report%'"), std::wstring::npos);

    const std::wstring trimmed = BuildWindowsSearchSql(L"  family photo  ", 2);
    EXPECT_NE(trimmed.find(L"LIKE '%family photo%'"), std::wstring::npos);
}

TEST(WindowsSearchHitMapping, MapsFieldsAndDerivesParentDirectory) {
    const WindowsSearchRow row{.title = L"report.txt",
                               .path = L"C:\\Users\\me\\Documents\\report.txt",
                               .directory = false,
                               .size_bytes = 2048,
                               .mtime_unix = 1700000000};
    const WindowsSearchHit hit = MakeWindowsSearchHit(row);
    EXPECT_EQ(hit.title, "report.txt");
    EXPECT_EQ(hit.path, "C:\\Users\\me\\Documents\\report.txt");
    EXPECT_EQ(hit.subtitle, "C:\\Users\\me\\Documents");
    EXPECT_EQ(hit.kind, SPOT_ITEM_FILE);
    EXPECT_EQ(hit.size_bytes, 2048u);
    EXPECT_EQ(hit.mtime_unix, 1700000000u);
}

TEST(WindowsSearchHitMapping, FallsBackToFileNameAndHandlesFoldersAndRoots) {
    WindowsSearchRow folder;
    folder.path = L"C:\\Temp\\folder";
    folder.directory = true;
    WindowsSearchHit hit = MakeWindowsSearchHit(folder);
    EXPECT_EQ(hit.title, "folder");
    EXPECT_EQ(hit.subtitle, "C:\\Temp");
    EXPECT_EQ(hit.kind, SPOT_ITEM_FOLDER);

    WindowsSearchRow root;
    root.path = L"C:\\boot.ini";
    hit = MakeWindowsSearchHit(root);
    EXPECT_EQ(hit.title, "boot.ini");
    EXPECT_EQ(hit.subtitle, "C:\\");

    WindowsSearchRow unicode;
    unicode.title = L"报告.txt";
    unicode.path = L"C:\\Users\\me\\报告.txt";
    hit = MakeWindowsSearchHit(unicode);
    EXPECT_EQ(hit.title, "报告.txt");
    EXPECT_EQ(hit.path, "C:\\Users\\me\\报告.txt");

    const WindowsSearchHit empty = MakeWindowsSearchHit(WindowsSearchRow{});
    EXPECT_TRUE(empty.path.empty());
    EXPECT_TRUE(empty.title.empty());
}

TEST(WindowsSearchItem, ConvertsHitWithDeepSourceAndStablePathId) {
    WindowsSearchHit hit;
    hit.title = "report.txt";
    hit.path = "C:\\Users\\me\\报告.txt";
    hit.subtitle = "C:\\Users\\me";
    hit.kind = SPOT_ITEM_FOLDER;
    hit.size_bytes = 10;
    hit.mtime_unix = 20;

    const SearchItem item = MakeWindowsSearchItem(hit);
    EXPECT_EQ(item.id, spot::platform::StablePathId(hit.path));
    EXPECT_EQ(item.kind, SPOT_ITEM_FOLDER);
    EXPECT_EQ(item.source, SPOT_SOURCE_DEEP);
    EXPECT_EQ(item.match, SPOT_MATCH_SUBSTRING);
    EXPECT_GE(item.score, 400u);
    EXPECT_LE(item.score, 600u);
    EXPECT_EQ(item.title, "report.txt");
    EXPECT_EQ(item.subtitle, "C:\\Users\\me");
    EXPECT_EQ(item.target, "C:\\Users\\me\\报告.txt");
}

TEST(WindowsSearchIndex, ClearsOutputOnCancelAndSkipsEmptyQueries) {
    CancelSource cancel;
    std::vector<WindowsSearchHit> hits(1);
    EXPECT_EQ(SearchWindowsIndex("", 5, cancel, hits), SPOT_OK);
    EXPECT_TRUE(hits.empty());

    hits.emplace_back();
    EXPECT_EQ(SearchWindowsIndex("report", 0, cancel, hits), SPOT_OK);
    EXPECT_TRUE(hits.empty());

    hits.emplace_back();
    cancel.cancel();
    EXPECT_EQ(SearchWindowsIndex("report", 5, cancel, hits), SPOT_ERR_CANCELLED);
    EXPECT_TRUE(hits.empty());
}

TEST(WindowsSearchSource, ReportsNameAndHandlesBoundaries) {
    WindowsSearchSource source;
    EXPECT_EQ(source.Name(), std::string_view{"windows_search"});

    CancelSource cancel;
    std::vector<SearchItem> items(1);
    EXPECT_EQ(source.Search("", 5, cancel, items), SPOT_OK);
    EXPECT_TRUE(items.empty());

    items.emplace_back();
    EXPECT_EQ(source.Search("report", 0, cancel, items), SPOT_OK);
    EXPECT_TRUE(items.empty());

    items.emplace_back();
    cancel.cancel();
    EXPECT_EQ(source.Search("report", 5, cancel, items), SPOT_ERR_CANCELLED);
    EXPECT_TRUE(items.empty());
}

/* 真实调用：只要求不崩溃且状态合法；没有可用索引时跳过。 */
TEST(WindowsSearchIndex, SmokeQueryIsSafeOnThisMachine) {
    CancelSource cancel;
    std::vector<WindowsSearchHit> hits;
    const spot_status status = SearchWindowsIndex("report", 5, cancel, hits);
    if (status == SPOT_ERR_UNSUPPORTED || status == SPOT_ERR_IO) {
        GTEST_SKIP() << "Windows Search index unavailable: " << spot_status_name(status);
    }
    ASSERT_EQ(status, SPOT_OK);
    EXPECT_LE(hits.size(), 5u);
    for (const WindowsSearchHit& hit : hits) {
        EXPECT_FALSE(hit.path.empty());
        EXPECT_FALSE(hit.title.empty());
        EXPECT_TRUE(hit.kind == SPOT_ITEM_FILE || hit.kind == SPOT_ITEM_FOLDER);
    }
}

TEST(WindowsSearchSource, SmokeSearchReturnsLegalItems) {
    WindowsSearchSource source;
    CancelSource cancel;
    std::vector<SearchItem> items;
    const spot_status status = source.Search("report", 3, cancel, items);
    if (status == SPOT_ERR_UNSUPPORTED || status == SPOT_ERR_IO) {
        GTEST_SKIP() << "Windows Search index unavailable: " << spot_status_name(status);
    }
    ASSERT_EQ(status, SPOT_OK);
    EXPECT_LE(items.size(), 3u);
    for (const SearchItem& item : items) {
        EXPECT_EQ(item.source, SPOT_SOURCE_DEEP);
        EXPECT_EQ(item.match, SPOT_MATCH_SUBSTRING);
        EXPECT_FALSE(item.target.empty());
        EXPECT_EQ(item.id, spot::platform::StablePathId(item.target));
    }
}

} // namespace
