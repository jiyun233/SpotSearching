#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include <sqlite3.h>

#include "spot/core/interop.hpp"
#include "spot/history/history.h"

namespace {

constexpr std::uint64_t kNow = 1'700'000'000ull;

std::string ViewOf(spot_str text) {
    return std::string{text.data != nullptr ? text.data : "", text.len};
}

} // namespace

class HistoryTest : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto stamp = std::to_string(::testing::UnitTest::GetInstance()->random_seed());
        database_ =
            std::filesystem::temp_directory_path() /
            ("spot_history_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" + stamp + ".db");
        RemoveDatabase();
    }

    void TearDown() override {
        spot_history_destroy(history);
        history = nullptr;
        RemoveDatabase();
    }

    void RemoveDatabase() const {
        std::error_code error;
        std::filesystem::remove(database_, error);
        for (const char* suffix : {"-wal", "-shm", "-journal"}) {
            std::filesystem::remove(database_.string() + suffix, error);
        }
    }

    spot_history* Open() {
        spot_history* opened = nullptr;
        EXPECT_EQ(spot_history_open_checked(database_.string().c_str(), &opened), SPOT_OK);
        return opened;
    }

    std::filesystem::path database_;
    spot_history* history = nullptr;
};

TEST_F(HistoryTest, PersistsQueriesAndLaunchesAcrossReopen) {
    history = Open();
    ASSERT_NE(history, nullptr);

    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("code"), kNow), SPOT_OK);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("报告"), kNow + 1), SPOT_OK);
    ASSERT_EQ(spot_history_record_launch(history, 7, SPOT_ITEM_APP, spot_str_from_cstr("Visual Studio Code"),
                                         spot_str_from_cstr("C:/Tools"), spot_str_from_cstr("C:/Tools/Code.exe"), kNow),
              SPOT_OK);
    EXPECT_EQ(spot_history_query_count(history), 2u);
    EXPECT_EQ(spot_history_launch_count(history), 1u);

    spot_history_destroy(history);
    history = Open();
    ASSERT_NE(history, nullptr);

    EXPECT_EQ(spot_history_query_count(history), 2u);
    EXPECT_EQ(spot_history_launch_count(history), 1u);

    spot_history_query queries[4]{};
    std::size_t count = 0;
    ASSERT_EQ(spot_history_recent_queries(history, 4, queries, 4, &count), SPOT_OK);
    ASSERT_EQ(count, 2u);
    EXPECT_EQ(ViewOf(queries[0].query), "报告");
    EXPECT_EQ(queries[0].last_used_unix, kNow + 1);
    EXPECT_EQ(queries[0].count, 1u);
    EXPECT_EQ(ViewOf(queries[1].query), "code");
    EXPECT_EQ(queries[1].last_used_unix, kNow);
    EXPECT_EQ(queries[1].count, 1u);

    spot_history_launch launches[2]{};
    ASSERT_EQ(spot_history_recent_launches(history, 2, launches, 2, &count), SPOT_OK);
    ASSERT_EQ(count, 1u);
    EXPECT_EQ(launches[0].id, 7u);
    EXPECT_EQ(launches[0].kind, SPOT_ITEM_APP);
    EXPECT_EQ(ViewOf(launches[0].title), "Visual Studio Code");
    EXPECT_EQ(ViewOf(launches[0].subtitle), "C:/Tools");
    EXPECT_EQ(ViewOf(launches[0].target), "C:/Tools/Code.exe");
    EXPECT_EQ(launches[0].last_used_unix, kNow);
    EXPECT_EQ(launches[0].count, 1u);
}

TEST_F(HistoryTest, UpsertAccumulatesCountAndReplacesLaunchFields) {
    history = Open();
    ASSERT_NE(history, nullptr);

    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("code"), kNow), SPOT_OK);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("code"), kNow + 5), SPOT_OK);
    EXPECT_EQ(spot_history_query_count(history), 1u);

    spot_history_query queries[2]{};
    std::size_t count = 0;
    ASSERT_EQ(spot_history_recent_queries(history, 2, queries, 2, &count), SPOT_OK);
    ASSERT_EQ(count, 1u);
    EXPECT_EQ(ViewOf(queries[0].query), "code");
    EXPECT_EQ(queries[0].count, 2u);
    EXPECT_EQ(queries[0].last_used_unix, kNow + 5);

    ASSERT_EQ(spot_history_record_launch(history, 7, SPOT_ITEM_APP, spot_str_from_cstr("Old"), spot_str_empty(),
                                         spot_str_from_cstr("C:/old.exe"), kNow),
              SPOT_OK);
    ASSERT_EQ(spot_history_record_launch(history, 7, SPOT_ITEM_FILE, spot_str_from_cstr("New"),
                                         spot_str_from_cstr("C:/new"), spot_str_from_cstr("C:/new.txt"), kNow + 9),
              SPOT_OK);
    EXPECT_EQ(spot_history_launch_count(history), 1u);

    spot_history_launch launches[2]{};
    ASSERT_EQ(spot_history_recent_launches(history, 2, launches, 2, &count), SPOT_OK);
    ASSERT_EQ(count, 1u);
    EXPECT_EQ(launches[0].id, 7u);
    EXPECT_EQ(launches[0].kind, SPOT_ITEM_FILE);
    EXPECT_EQ(ViewOf(launches[0].title), "New");
    EXPECT_EQ(ViewOf(launches[0].subtitle), "C:/new");
    EXPECT_EQ(ViewOf(launches[0].target), "C:/new.txt");
    EXPECT_EQ(launches[0].count, 2u);
    EXPECT_EQ(launches[0].last_used_unix, kNow + 9);
}

TEST_F(HistoryTest, RecentQueriesSortByLastUsedThenQueryText) {
    history = Open();
    ASSERT_NE(history, nullptr);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("alpha"), 100), SPOT_OK);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("gamma"), 200), SPOT_OK);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("beta"), 200), SPOT_OK);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("delta"), 150), SPOT_OK);

    spot_history_query queries[4]{};
    std::size_t count = 0;
    ASSERT_EQ(spot_history_recent_queries(history, 4, queries, 4, &count), SPOT_OK);
    ASSERT_EQ(count, 4u);
    EXPECT_EQ(ViewOf(queries[0].query), "beta");
    EXPECT_EQ(ViewOf(queries[1].query), "gamma");
    EXPECT_EQ(ViewOf(queries[2].query), "delta");
    EXPECT_EQ(ViewOf(queries[3].query), "alpha");

    ASSERT_EQ(spot_history_recent_queries(history, 2, queries, 4, &count), SPOT_OK);
    ASSERT_EQ(count, 2u);
    EXPECT_EQ(ViewOf(queries[0].query), "beta");
    EXPECT_EQ(ViewOf(queries[1].query), "gamma");
}

TEST_F(HistoryTest, RecentLaunchesSortByLastUsedThenId) {
    history = Open();
    ASSERT_NE(history, nullptr);
    ASSERT_EQ(spot_history_record_launch(history, 5, SPOT_ITEM_APP, spot_str_from_cstr("five"), spot_str_empty(),
                                         spot_str_from_cstr("C:/5.exe"), 100),
              SPOT_OK);
    ASSERT_EQ(spot_history_record_launch(history, 9, SPOT_ITEM_APP, spot_str_from_cstr("nine"), spot_str_empty(),
                                         spot_str_from_cstr("C:/9.exe"), 200),
              SPOT_OK);
    ASSERT_EQ(spot_history_record_launch(history, 3, SPOT_ITEM_FILE, spot_str_from_cstr("three"), spot_str_empty(),
                                         spot_str_from_cstr("C:/3.txt"), 200),
              SPOT_OK);

    spot_history_launch launches[3]{};
    std::size_t count = 0;
    ASSERT_EQ(spot_history_recent_launches(history, 3, launches, 3, &count), SPOT_OK);
    ASSERT_EQ(count, 3u);
    EXPECT_EQ(launches[0].id, 3u);
    EXPECT_EQ(launches[1].id, 9u);
    EXPECT_EQ(launches[2].id, 5u);
}

TEST_F(HistoryTest, RecentQueriesReportsRequiredCountWhenBufferIsSmall) {
    history = Open();
    ASSERT_NE(history, nullptr);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("one"), 100), SPOT_OK);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("two"), 200), SPOT_OK);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("three"), 300), SPOT_OK);

    spot_history_query small[2]{};
    std::size_t count = 99;
    EXPECT_EQ(spot_history_recent_queries(history, 3, small, 2, &count), SPOT_ERR_BUFFER_TOO_SMALL);
    EXPECT_EQ(count, 3u);
    /* 缓冲区不足时不写入 out。 */
    EXPECT_EQ(small[0].query.data, nullptr);

    count = 99;
    EXPECT_EQ(spot_history_recent_queries(history, 2, small, 1, &count), SPOT_ERR_BUFFER_TOO_SMALL);
    EXPECT_EQ(count, 2u);

    count = 99;
    EXPECT_EQ(spot_history_recent_queries(history, 3, nullptr, 0, &count), SPOT_ERR_BUFFER_TOO_SMALL);
    EXPECT_EQ(count, 3u);

    spot_history_query full[3]{};
    count = 0;
    ASSERT_EQ(spot_history_recent_queries(history, 3, full, 3, &count), SPOT_OK);
    ASSERT_EQ(count, 3u);
    EXPECT_EQ(ViewOf(full[0].query), "three");
    EXPECT_EQ(ViewOf(full[1].query), "two");
    EXPECT_EQ(ViewOf(full[2].query), "one");

    count = 99;
    ASSERT_EQ(spot_history_recent_queries(history, 0, full, 3, &count), SPOT_OK);
    EXPECT_EQ(count, 0u);

    /* 启动历史使用同一约定。 */
    ASSERT_EQ(spot_history_record_launch(history, 1, SPOT_ITEM_APP, spot_str_from_cstr("a"), spot_str_empty(),
                                         spot_str_from_cstr("C:/a.exe"), 100),
              SPOT_OK);
    ASSERT_EQ(spot_history_record_launch(history, 2, SPOT_ITEM_APP, spot_str_from_cstr("b"), spot_str_empty(),
                                         spot_str_from_cstr("C:/b.exe"), 200),
              SPOT_OK);
    spot_history_launch one[1]{};
    count = 99;
    EXPECT_EQ(spot_history_recent_launches(history, 5, one, 1, &count), SPOT_ERR_BUFFER_TOO_SMALL);
    EXPECT_EQ(count, 2u);
    EXPECT_EQ(one[0].title.data, nullptr);
}

TEST_F(HistoryTest, RejectsInvalidArguments) {
    EXPECT_EQ(spot_history_open(nullptr), nullptr);
    EXPECT_EQ(spot_history_open(""), nullptr);
    spot_history* opened = nullptr;
    EXPECT_EQ(spot_history_open_checked(nullptr, &opened), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(opened, nullptr);
    EXPECT_EQ(spot_history_open_checked("", &opened), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(opened, nullptr);
    EXPECT_EQ(spot_history_open_checked(database_.string().c_str(), nullptr), SPOT_ERR_INVALID_ARGUMENT);

    EXPECT_EQ(spot_history_record_query(nullptr, spot_str_from_cstr("code"), kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_record_launch(nullptr, 1, SPOT_ITEM_APP, spot_str_from_cstr("a"), spot_str_empty(),
                                         spot_str_from_cstr("b"), kNow),
              SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_query_count(nullptr), 0u);
    EXPECT_EQ(spot_history_launch_count(nullptr), 0u);
    std::size_t count = 0;
    EXPECT_EQ(spot_history_recent_queries(nullptr, 1, nullptr, 0, &count), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_recent_launches(nullptr, 1, nullptr, 0, &count), SPOT_ERR_INVALID_ARGUMENT);
    spot_history_destroy(nullptr);

    history = Open();
    ASSERT_NE(history, nullptr);
    EXPECT_EQ(spot_history_record_query(history, spot_str_empty(), kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_record_query(history, spot_str_from("", 0), kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_record_query(history, spot_str_from(nullptr, 0), kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_record_launch(history, 0, SPOT_ITEM_APP, spot_str_from_cstr("title"), spot_str_empty(),
                                         spot_str_from_cstr("target"), kNow),
              SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_record_launch(history, 1, static_cast<spot_item_kind>(999), spot_str_from_cstr("title"),
                                         spot_str_empty(), spot_str_from_cstr("target"), kNow),
              SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_query_count(history), 0u);
    EXPECT_EQ(spot_history_launch_count(history), 0u);

    spot_history_query queries[1]{};
    EXPECT_EQ(spot_history_recent_queries(history, 1, queries, 1, nullptr), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_recent_queries(history, 1, nullptr, 1, &count), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_history_recent_launches(history, 1, nullptr, 1, &count), SPOT_ERR_INVALID_ARGUMENT);
    ASSERT_EQ(spot_history_recent_queries(history, 1, queries, 1, &count), SPOT_OK);
    EXPECT_EQ(count, 0u);
    ASSERT_EQ(spot_history_recent_launches(history, 1, nullptr, 0, &count), SPOT_OK);
    EXPECT_EQ(count, 0u);
}

TEST_F(HistoryTest, CorruptDatabaseFailsWithoutCrashing) {
    {
        std::ofstream stream(database_, std::ios::binary | std::ios::trunc);
        stream << "this is not a sqlite database, only garbage bytes";
    }

    spot_history* opened = nullptr;
    EXPECT_EQ(spot_history_open_checked(database_.string().c_str(), &opened), SPOT_ERR_PARSE);
    EXPECT_EQ(opened, nullptr);
    EXPECT_EQ(spot_history_open(database_.string().c_str()), nullptr);
}

TEST_F(HistoryTest, MissingParentDirectoryFailsToOpen) {
    const auto missing = database_.parent_path() / (database_.filename().string() + "_missing_dir") / "history.db";
    spot_history* opened = nullptr;
    EXPECT_EQ(spot_history_open_checked(missing.string().c_str(), &opened), SPOT_ERR_IO);
    EXPECT_EQ(opened, nullptr);
    EXPECT_EQ(spot_history_open(missing.string().c_str()), nullptr);
}

TEST_F(HistoryTest, ReopenAfterFileDeletionStartsFresh) {
    history = Open();
    ASSERT_NE(history, nullptr);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("code"), kNow), SPOT_OK);
    spot_history_destroy(history);
    history = nullptr;

    RemoveDatabase();
    history = Open();
    ASSERT_NE(history, nullptr);
    EXPECT_EQ(spot_history_query_count(history), 0u);
    EXPECT_EQ(spot_history_launch_count(history), 0u);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("fresh"), kNow), SPOT_OK);
    EXPECT_EQ(spot_history_query_count(history), 1u);
}

TEST_F(HistoryTest, FutureSchemaVersionIsRejectedWithoutModifyingData) {
    {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open(database_.string().c_str(), &db), SQLITE_OK);
        char* message = nullptr;
        const int rc = sqlite3_exec(db,
                                    "CREATE TABLE query_history (query TEXT PRIMARY KEY, last_used INTEGER NOT NULL,"
                                    " count INTEGER NOT NULL);"
                                    "INSERT INTO query_history VALUES ('future', 5, 1);"
                                    "PRAGMA user_version = 2;",
                                    nullptr, nullptr, &message);
        const std::string error = message != nullptr ? message : "";
        sqlite3_free(message);
        sqlite3_close(db);
        ASSERT_EQ(rc, SQLITE_OK) << error;
    }

    spot_history* opened = nullptr;
    EXPECT_EQ(spot_history_open_checked(database_.string().c_str(), &opened), SPOT_ERR_UNSUPPORTED);
    EXPECT_EQ(opened, nullptr);
    EXPECT_EQ(spot_history_open(database_.string().c_str()), nullptr);

    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open_v2(database_.string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    EXPECT_EQ(sqlite3_column_int(stmt, 0), 2);
    sqlite3_finalize(stmt);
    stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT count(*) FROM query_history", -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    EXPECT_EQ(sqlite3_column_int(stmt, 0), 1);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
}

TEST_F(HistoryTest, RepeatedRecentCallsRefreshBorrowedStrings) {
    history = Open();
    ASSERT_NE(history, nullptr);
    ASSERT_EQ(spot_history_record_query(history, spot_str_from_cstr("code"), kNow), SPOT_OK);
    ASSERT_EQ(spot_history_record_launch(history, 7, SPOT_ITEM_APP, spot_str_from_cstr("Code"),
                                         spot_str_from_cstr("C:/Tools"), spot_str_from_cstr("C:/Tools/Code.exe"), kNow),
              SPOT_OK);

    spot_history_query queries[1]{};
    std::size_t count = 0;
    ASSERT_EQ(spot_history_recent_queries(history, 1, queries, 1, &count), SPOT_OK);
    ASSERT_EQ(count, 1u);
    const std::string first = ViewOf(queries[0].query);
    EXPECT_EQ(first, "code");

    spot_history_launch launches[1]{};
    ASSERT_EQ(spot_history_recent_launches(history, 1, launches, 1, &count), SPOT_OK);
    ASSERT_EQ(count, 1u);
    EXPECT_EQ(ViewOf(launches[0].title), "Code");

    ASSERT_EQ(spot_history_recent_queries(history, 1, queries, 1, &count), SPOT_OK);
    ASSERT_EQ(count, 1u);
    EXPECT_EQ(ViewOf(queries[0].query), first);
}

TEST_F(HistoryTest, InteropHistoryWrapsOpenAndRecentCalls) {
    {
        spot::interop::History wrapped;
        ASSERT_FALSE(wrapped.valid());
        ASSERT_EQ(wrapped.open(database_.string()), SPOT_OK);
        ASSERT_TRUE(wrapped.valid());
        ASSERT_EQ(wrapped.record_query("code", kNow), SPOT_OK);
        ASSERT_EQ(wrapped.record_launch(7, SPOT_ITEM_APP, "Code", "C:/Tools", "C:/Tools/Code.exe", kNow), SPOT_OK);
        EXPECT_EQ(wrapped.query_count(), 1u);
        EXPECT_EQ(wrapped.launch_count(), 1u);

        spot_history_query queries[1]{};
        std::size_t count = 0;
        ASSERT_EQ(wrapped.recent_queries(1, queries, count), SPOT_OK);
        ASSERT_EQ(count, 1u);
        EXPECT_EQ(ViewOf(queries[0].query), "code");

        spot_history_launch launches[1]{};
        ASSERT_EQ(wrapped.recent_launches(1, launches, count), SPOT_OK);
        ASSERT_EQ(count, 1u);
        EXPECT_EQ(launches[0].id, 7u);
    }

    spot::interop::History reopened;
    ASSERT_EQ(reopened.open(database_.string()), SPOT_OK);
    EXPECT_EQ(reopened.query_count(), 1u);
    EXPECT_EQ(reopened.launch_count(), 1u);

    /* 打开失败时保留原句柄与数据。 */
    EXPECT_EQ(reopened.open(""), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_TRUE(reopened.valid());
    EXPECT_EQ(reopened.query_count(), 1u);
}
