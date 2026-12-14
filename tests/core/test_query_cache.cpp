#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include <sqlite3.h>

#include "spot/cache/query_cache.h"
#include "spot/core/interop.hpp"

namespace {

constexpr std::uint64_t kNow = 1'700'000'000ull;

spot_cache_hit MakeHit(std::uint64_t id, std::uint32_t use_count) {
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

std::string ViewOf(spot_str text) {
    return std::string{text.data != nullptr ? text.data : "", text.len};
}

long long QueryInt(const std::string& path, const char* sql) {
    sqlite3* db = nullptr;
    long long value = -1;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
            value = sqlite3_column_int64(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return value;
}

} // namespace

class QueryCacheTest : public ::testing::Test {
  protected:
    void SetUp() override {
        cache = spot_query_cache_create(2);
        ASSERT_NE(cache, nullptr);
        spot_result_list_init(&results);
    }

    void TearDown() override {
        spot_result_list_free(&results);
        spot_query_cache_destroy(cache);
    }

    spot_query_cache* cache = nullptr;
    spot_result_list results{};
};

TEST_F(QueryCacheTest, RecordThenLookupReturnsCachedEntry) {
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("code"), &hit, kNow), SPOT_OK);
    EXPECT_EQ(spot_query_cache_size(cache), 1u);

    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("CODE"), 5, kNow, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 7u);
    EXPECT_EQ(results.items[0].source, SPOT_SOURCE_CACHE);
}

TEST_F(QueryCacheTest, LookupIsCaseInsensitive) {
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("Code"), &hit, kNow), SPOT_OK);

    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("cOdE"), 5, kNow, &results), SPOT_OK);
    EXPECT_EQ(results.count, 1u);
}

TEST_F(QueryCacheTest, MissingQueryReturnsEmptyList) {
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("nothing"), 5, kNow, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST_F(QueryCacheTest, RepeatedRecordIncrementsUsage) {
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

TEST_F(QueryCacheTest, LruEvictsOldestQuery) {
    const spot_cache_hit hit = MakeHit(1, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("one"), &hit, kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("two"), &hit, kNow + 10), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("three"), &hit, kNow + 20), SPOT_OK);

    EXPECT_LE(spot_query_cache_size(cache), 2u);

    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("one"), 5, kNow + 30, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST_F(QueryCacheTest, PruneRemovesStaleQueries) {
    const spot_cache_hit hit = MakeHit(1, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("stale"), &hit, kNow), SPOT_OK);

    EXPECT_EQ(spot_query_cache_prune(cache, kNow + 7200, 3600), 1u);
    EXPECT_EQ(spot_query_cache_size(cache), 0u);
}

TEST_F(QueryCacheTest, RejectsEmptyQueryOrZeroId) {
    const spot_cache_hit valid = MakeHit(1, 1);
    spot_cache_hit invalid = MakeHit(0, 1);

    EXPECT_EQ(spot_query_cache_record(cache, spot_str_empty(), &valid, kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("code"), &invalid, kNow), SPOT_ERR_INVALID_ARGUMENT);
}

class QueryCachePersistenceTest : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto stamp = std::to_string(::testing::UnitTest::GetInstance()->random_seed());
        database_ =
            std::filesystem::temp_directory_path() /
            ("spot_query_cache_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" + stamp + ".db");
        RemoveDatabase();
    }

    void TearDown() override {
        RemoveDatabase();
    }

    void RemoveDatabase() const {
        std::error_code error;
        std::filesystem::remove(database_, error);
        for (const char* suffix : {"-wal", "-shm", "-journal"}) {
            std::filesystem::remove(database_.string() + suffix, error);
        }
    }

    std::string Path() const {
        return database_.string();
    }

    std::filesystem::path database_;
};

TEST_F(QueryCachePersistenceTest, SaveThenLoadRoundTripsQueriesAndEntries) {
    spot_query_cache* source = spot_query_cache_create(8);
    ASSERT_NE(source, nullptr);

    spot_cache_hit code = MakeHit(7, 3);
    code.last_used_unix = kNow - 50;
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("code"), &code, kNow - 40), SPOT_OK);
    spot_cache_hit docs = MakeHit(9, 1);
    docs.kind = SPOT_ITEM_FILE;
    docs.title = spot_str_from_cstr("报告.docx");
    docs.subtitle = spot_str_from_cstr("C:/Docs");
    docs.target = spot_str_from_cstr("C:/Docs/report.docx");
    docs.last_used_unix = kNow - 10;
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("code"), &docs, kNow - 30), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("docs"), &docs, kNow), SPOT_OK);

    ASSERT_EQ(spot_query_cache_save(source, Path().c_str()), SPOT_OK);
    spot_query_cache_destroy(source);

    /* 快照为独立可读的单文件、版本号正确、字段完整。 */
    EXPECT_FALSE(std::filesystem::exists(Path() + "-wal"));
    EXPECT_EQ(QueryInt(Path(), "PRAGMA user_version"), 1);
    EXPECT_EQ(QueryInt(Path(), "SELECT count(*) FROM queries"), 2);
    EXPECT_EQ(QueryInt(Path(), "SELECT count(*) FROM entries"), 3);
    EXPECT_EQ(QueryInt(Path(), "SELECT use_count FROM entries WHERE query_key='code' AND id=7"), 3);
    EXPECT_EQ(QueryInt(Path(), "SELECT last_used FROM entries WHERE query_key='code' AND id=7"),
              static_cast<long long>(kNow) - 50);
    EXPECT_EQ(QueryInt(Path(), "SELECT last_access FROM queries WHERE key='code'"), static_cast<long long>(kNow) - 30);
    EXPECT_EQ(QueryInt(Path(), "SELECT kind FROM entries WHERE query_key='docs' AND id=9"), SPOT_ITEM_FILE);

    spot_query_cache* loaded = spot_query_cache_create(8);
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_query_cache_load(loaded, Path().c_str(), kNow + 100), SPOT_OK);
    EXPECT_EQ(spot_query_cache_size(loaded), 2u);

    spot_result_list results{};
    spot_result_list_init(&results);
    /* 查询 key 大小写不敏感，条目内容随快照恢复。 */
    ASSERT_EQ(spot_query_cache_lookup(loaded, spot_str_from_cstr("CODE"), 10, kNow + 100, &results), SPOT_OK);
    ASSERT_EQ(results.count, 2u);
    bool saw_code = false;
    bool saw_docs = false;
    for (std::size_t i = 0; i < results.count; ++i) {
        const spot_result& item = results.items[i];
        EXPECT_EQ(item.source, SPOT_SOURCE_CACHE);
        if (item.id == 7) {
            saw_code = true;
            EXPECT_EQ(item.kind, SPOT_ITEM_APP);
            EXPECT_EQ(ViewOf(item.title), "Visual Studio Code");
            EXPECT_EQ(ViewOf(item.target), "C:/Tools/Code.exe");
        } else if (item.id == 9) {
            saw_docs = true;
            EXPECT_EQ(item.kind, SPOT_ITEM_FILE);
            EXPECT_EQ(ViewOf(item.title), "报告.docx");
            EXPECT_EQ(ViewOf(item.subtitle), "C:/Docs");
            EXPECT_EQ(ViewOf(item.target), "C:/Docs/report.docx");
        }
    }
    EXPECT_TRUE(saw_code);
    EXPECT_TRUE(saw_docs);

    spot_result_list_clear(&results);
    ASSERT_EQ(spot_query_cache_lookup(loaded, spot_str_from_cstr("docs"), 10, kNow + 100, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 9u);

    spot_result_list_clear(&results);
    ASSERT_EQ(spot_query_cache_lookup(loaded, spot_str_from_cstr("missing"), 10, kNow + 100, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);

    spot_result_list_free(&results);
    spot_query_cache_destroy(loaded);
}

TEST_F(QueryCachePersistenceTest, SavesEmptyCacheAsValidSnapshotAndReplacesContent) {
    spot_query_cache* empty = spot_query_cache_create(4);
    ASSERT_NE(empty, nullptr);
    ASSERT_EQ(spot_query_cache_save(empty, Path().c_str()), SPOT_OK);
    spot_query_cache_destroy(empty);

    EXPECT_EQ(QueryInt(Path(), "PRAGMA user_version"), 1);
    EXPECT_EQ(QueryInt(Path(), "SELECT count(*) FROM queries"), 0);
    EXPECT_EQ(QueryInt(Path(), "SELECT count(*) FROM entries"), 0);

    spot_query_cache* loaded = spot_query_cache_create(4);
    ASSERT_NE(loaded, nullptr);
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(loaded, spot_str_from_cstr("keep"), &hit, kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_load(loaded, Path().c_str(), kNow), SPOT_OK);
    EXPECT_EQ(spot_query_cache_size(loaded), 0u);
    spot_query_cache_destroy(loaded);
}

TEST_F(QueryCachePersistenceTest, MissingFileReturnsNotFoundAndKeepsCache) {
    spot_query_cache* cache = spot_query_cache_create(4);
    ASSERT_NE(cache, nullptr);
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("keep"), &hit, kNow), SPOT_OK);

    EXPECT_EQ(spot_query_cache_load(cache, Path().c_str(), kNow), SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(spot_query_cache_size(cache), 1u);

    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("keep"), 5, kNow, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 7u);
    spot_result_list_free(&results);

    EXPECT_EQ(spot_query_cache_save(nullptr, Path().c_str()), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_query_cache_save(cache, nullptr), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_query_cache_save(cache, ""), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_query_cache_load(nullptr, Path().c_str(), kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_query_cache_load(cache, nullptr, kNow), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_query_cache_load(cache, "", kNow), SPOT_ERR_INVALID_ARGUMENT);
    spot_query_cache_destroy(cache);
}

TEST_F(QueryCachePersistenceTest, CorruptSnapshotReturnsParseAndKeepsCache) {
    {
        std::ofstream stream(Path(), std::ios::binary | std::ios::trunc);
        stream << "definitely not a sqlite snapshot";
    }
    spot_query_cache* cache = spot_query_cache_create(4);
    ASSERT_NE(cache, nullptr);
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("keep"), &hit, kNow), SPOT_OK);

    EXPECT_EQ(spot_query_cache_load(cache, Path().c_str(), kNow), SPOT_ERR_PARSE);
    EXPECT_EQ(spot_query_cache_size(cache), 1u);

    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("keep"), 5, kNow, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 7u);
    spot_result_list_free(&results);
    spot_query_cache_destroy(cache);
}

TEST_F(QueryCachePersistenceTest, VersionMismatchReturnsParseAndKeepsCache) {
    spot_query_cache* source = spot_query_cache_create(4);
    ASSERT_NE(source, nullptr);
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("stored"), &hit, kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_save(source, Path().c_str()), SPOT_OK);
    spot_query_cache_destroy(source);

    {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open(Path().c_str(), &db), SQLITE_OK);
        ASSERT_EQ(sqlite3_exec(db, "PRAGMA user_version = 2;", nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(db);
    }

    spot_query_cache* cache = spot_query_cache_create(4);
    ASSERT_NE(cache, nullptr);
    const spot_cache_hit keep = MakeHit(8, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("keep"), &keep, kNow), SPOT_OK);
    EXPECT_EQ(spot_query_cache_load(cache, Path().c_str(), kNow), SPOT_ERR_PARSE);
    EXPECT_EQ(spot_query_cache_size(cache), 1u);

    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("keep"), 5, kNow, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 8u);
    spot_result_list_free(&results);
    spot_query_cache_destroy(cache);
}

TEST_F(QueryCachePersistenceTest, InvalidRowsReturnParseAndKeepCache) {
    {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open(Path().c_str(), &db), SQLITE_OK);
        const int rc = sqlite3_exec(db,
                                    "CREATE TABLE queries (key TEXT PRIMARY KEY, last_access INTEGER NOT NULL);"
                                    "CREATE TABLE entries (query_key TEXT NOT NULL, id INTEGER NOT NULL,"
                                    " kind INTEGER NOT NULL, title TEXT NOT NULL, subtitle TEXT NOT NULL,"
                                    " target TEXT NOT NULL, use_count INTEGER NOT NULL, last_used INTEGER NOT NULL,"
                                    " PRIMARY KEY (query_key, id));"
                                    "INSERT INTO queries VALUES ('bad', 10);"
                                    "INSERT INTO entries VALUES ('bad', 0, 1, 't', '', 'x', 1, 10);"
                                    "PRAGMA user_version = 1;",
                                    nullptr, nullptr, nullptr);
        sqlite3_close(db);
        ASSERT_EQ(rc, SQLITE_OK);
    }

    spot_query_cache* cache = spot_query_cache_create(4);
    ASSERT_NE(cache, nullptr);
    const spot_cache_hit hit = MakeHit(7, 1);
    ASSERT_EQ(spot_query_cache_record(cache, spot_str_from_cstr("keep"), &hit, kNow), SPOT_OK);
    EXPECT_EQ(spot_query_cache_load(cache, Path().c_str(), kNow), SPOT_ERR_PARSE);
    EXPECT_EQ(spot_query_cache_size(cache), 1u);

    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("keep"), 5, kNow, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 7u);
    spot_result_list_free(&results);
    spot_query_cache_destroy(cache);
}

TEST_F(QueryCachePersistenceTest, LoadAfterRestartHitsLookup) {
    {
        spot_query_cache* first = spot_query_cache_create(4);
        ASSERT_NE(first, nullptr);
        const spot_cache_hit hit = MakeHit(7, 1);
        ASSERT_EQ(spot_query_cache_record(first, spot_str_from_cstr("code"), &hit, kNow), SPOT_OK);
        ASSERT_EQ(spot_query_cache_save(first, Path().c_str()), SPOT_OK);
        spot_query_cache_destroy(first);
    }

    spot_query_cache* second = spot_query_cache_create(4);
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(spot_query_cache_load(second, Path().c_str(), kNow + 10), SPOT_OK);
    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_query_cache_lookup(second, spot_str_from_cstr("code"), 5, kNow + 10, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 7u);
    EXPECT_EQ(results.items[0].kind, SPOT_ITEM_APP);
    EXPECT_EQ(results.items[0].source, SPOT_SOURCE_CACHE);
    EXPECT_EQ(ViewOf(results.items[0].title), "Visual Studio Code");
    EXPECT_EQ(ViewOf(results.items[0].target), "C:/Tools/Code.exe");
    spot_result_list_free(&results);
    spot_query_cache_destroy(second);
}

TEST_F(QueryCachePersistenceTest, LoadKeepsAtMostMaxQueriesByLastAccess) {
    spot_query_cache* source = spot_query_cache_create(8);
    ASSERT_NE(source, nullptr);
    const spot_cache_hit hit = MakeHit(1, 1);
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("old"), &hit, 100), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("mid"), &hit, 200), SPOT_OK);
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("new"), &hit, 300), SPOT_OK);
    ASSERT_EQ(spot_query_cache_save(source, Path().c_str()), SPOT_OK);
    spot_query_cache_destroy(source);

    spot_query_cache* cache = spot_query_cache_create(2);
    ASSERT_NE(cache, nullptr);
    ASSERT_EQ(spot_query_cache_load(cache, Path().c_str(), 1000), SPOT_OK);
    EXPECT_EQ(spot_query_cache_size(cache), 2u);

    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("old"), 5, 1000, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
    spot_result_list_clear(&results);
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("mid"), 5, 1000, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 1u);
    spot_result_list_clear(&results);
    ASSERT_EQ(spot_query_cache_lookup(cache, spot_str_from_cstr("new"), 5, 1000, &results), SPOT_OK);
    EXPECT_EQ(results.count, 1u);
    spot_result_list_free(&results);
    spot_query_cache_destroy(cache);
}

TEST_F(QueryCachePersistenceTest, SaveOverwritesExistingSnapshot) {
    spot_query_cache* first = spot_query_cache_create(4);
    ASSERT_NE(first, nullptr);
    const spot_cache_hit stale = MakeHit(1, 1);
    ASSERT_EQ(spot_query_cache_record(first, spot_str_from_cstr("stale"), &stale, kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_save(first, Path().c_str()), SPOT_OK);
    spot_query_cache_destroy(first);

    spot_query_cache* second = spot_query_cache_create(4);
    ASSERT_NE(second, nullptr);
    const spot_cache_hit fresh = MakeHit(2, 1);
    ASSERT_EQ(spot_query_cache_record(second, spot_str_from_cstr("fresh"), &fresh, kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_save(second, Path().c_str()), SPOT_OK);
    spot_query_cache_destroy(second);

    EXPECT_EQ(QueryInt(Path(), "SELECT count(*) FROM queries"), 1);
    spot_query_cache* loaded = spot_query_cache_create(4);
    ASSERT_NE(loaded, nullptr);
    ASSERT_EQ(spot_query_cache_load(loaded, Path().c_str(), kNow), SPOT_OK);
    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_query_cache_lookup(loaded, spot_str_from_cstr("stale"), 5, kNow, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
    ASSERT_EQ(spot_query_cache_lookup(loaded, spot_str_from_cstr("fresh"), 5, kNow, &results), SPOT_OK);
    EXPECT_EQ(results.count, 1u);
    spot_result_list_free(&results);
    spot_query_cache_destroy(loaded);
}

TEST_F(QueryCachePersistenceTest, LoadClampsFutureTimestampsToNow) {
    spot_query_cache* source = spot_query_cache_create(4);
    ASSERT_NE(source, nullptr);
    spot_cache_hit hit = MakeHit(3, 1);
    hit.last_used_unix = kNow + 500;
    ASSERT_EQ(spot_query_cache_record(source, spot_str_from_cstr("future"), &hit, kNow + 600), SPOT_OK);
    ASSERT_EQ(spot_query_cache_save(source, Path().c_str()), SPOT_OK);
    spot_query_cache_destroy(source);

    spot_query_cache* cache = spot_query_cache_create(4);
    ASSERT_NE(cache, nullptr);
    ASSERT_EQ(spot_query_cache_load(cache, Path().c_str(), kNow), SPOT_OK);
    ASSERT_EQ(spot_query_cache_save(cache, Path().c_str()), SPOT_OK);
    EXPECT_EQ(QueryInt(Path(), "SELECT last_access FROM queries WHERE key='future'"), static_cast<long long>(kNow));
    EXPECT_EQ(QueryInt(Path(), "SELECT last_used FROM entries WHERE query_key='future' AND id=3"),
              static_cast<long long>(kNow));
    spot_query_cache_destroy(cache);
}

TEST_F(QueryCachePersistenceTest, InteropQueryCacheSavesAndLoads) {
    spot::interop::QueryCache cache(4);
    ASSERT_TRUE(cache.valid());
    const spot_cache_hit hit = MakeHit(7, 2);
    ASSERT_EQ(cache.record("code", hit, kNow), SPOT_OK);
    ASSERT_EQ(cache.save(Path()), SPOT_OK);

    spot::interop::QueryCache loaded(4);
    ASSERT_TRUE(loaded.valid());
    ASSERT_EQ(loaded.load(Path(), kNow + 10), SPOT_OK);
    EXPECT_EQ(loaded.size(), 1u);
    spot::interop::ResultList results;
    ASSERT_EQ(loaded.lookup("code", 5, kNow + 10, results), SPOT_OK);
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results.data()[0].id, 7u);

    const std::string missing = Path() + ".missing";
    EXPECT_EQ(loaded.load(missing, kNow), SPOT_ERR_NOT_FOUND);
    EXPECT_EQ(loaded.size(), 1u);
}
