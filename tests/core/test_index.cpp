#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

#include <sqlite3.h>

#include "spot/index/index.h"
#include "spot/scheduler/thread_pool.h"

namespace {

constexpr std::uint64_t kNow = 1'700'000'000ull;

spot_index_entry MakeEntry(std::uint64_t id, spot_item_kind kind, const char* title, const char* target,
                           const char* subtitle = "", const char* keywords = "") {
    spot_index_entry entry{};
    entry.id = id;
    entry.kind = kind;
    entry.title = spot_str_from_cstr(title);
    entry.subtitle = spot_str_from_cstr(subtitle);
    entry.target = spot_str_from_cstr(target);
    entry.keywords = spot_str_from_cstr(keywords);
    entry.size_bytes = 1024;
    entry.mtime_unix = kNow - 3600;
    return entry;
}

std::string ViewOf(spot_str text) {
    return std::string{text.data != nullptr ? text.data : "", text.len};
}

} // namespace

class IndexTest : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto stamp = std::to_string(::testing::UnitTest::GetInstance()->random_seed());
        database_ = std::filesystem::temp_directory_path() /
                    ("spot_index_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" + stamp + ".db");
        RemoveDatabase();
        index = spot_index_open(database_.string().c_str());
        ASSERT_NE(index, nullptr);
        spot_result_list_init(&results);
    }

    void TearDown() override {
        spot_result_list_free(&results);
        spot_index_destroy(index);
        RemoveDatabase();
    }

    void RemoveDatabase() const {
        std::error_code error;
        std::filesystem::remove(database_, error);
        std::filesystem::remove(database_.string() + "-wal", error);
        std::filesystem::remove(database_.string() + "-shm", error);
    }

    std::filesystem::path database_;
    spot_index* index = nullptr;
    spot_result_list results{};
};

TEST_F(IndexTest, SchemaVersionIsWritten) {
    std::uint32_t version = 0;
    ASSERT_EQ(spot_index_schema_version(index, &version), SPOT_OK);
    EXPECT_EQ(version, SPOT_INDEX_SCHEMA_VERSION);
}

TEST_F(IndexTest, SearchFindsIndexedEntryByPrefix) {
    const spot_index_entry entry =
        MakeEntry(11, SPOT_ITEM_APP, "Google Chrome", "C:/Apps/chrome.exe", "C:/Apps", "browser");
    ASSERT_EQ(spot_index_upsert(index, &entry, 1), SPOT_OK);
    EXPECT_EQ(spot_index_count(index), 1u);

    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("chr"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 11u);
    EXPECT_EQ(results.items[0].kind, SPOT_ITEM_APP);
    EXPECT_EQ(results.items[0].source, SPOT_SOURCE_INDEX);
    EXPECT_EQ(ViewOf(results.items[0].title), "Google Chrome");
    EXPECT_EQ(ViewOf(results.items[0].target), "C:/Apps/chrome.exe");
    EXPECT_GT(results.items[0].score, 0u);
}

TEST_F(IndexTest, SearchMatchesAnyIndexedField) {
    const spot_index_entry entry =
        MakeEntry(12, SPOT_ITEM_FILE, "报告.docx", "C:/Docs/report.docx", "C:/Docs", "季度 总结");
    ASSERT_EQ(spot_index_upsert(index, &entry, 1), SPOT_OK);

    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("季度"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 12u);
}

TEST_F(IndexTest, UpsertReplacesExistingRow) {
    const spot_index_entry first = MakeEntry(21, SPOT_ITEM_FILE, "alpha.txt", "C:/Docs/alpha.txt");
    const spot_index_entry second = MakeEntry(21, SPOT_ITEM_FILE, "beta.txt", "C:/Docs/beta.txt");
    ASSERT_EQ(spot_index_upsert(index, &first, 1), SPOT_OK);
    ASSERT_EQ(spot_index_upsert(index, &second, 1), SPOT_OK);
    EXPECT_EQ(spot_index_count(index), 1u);

    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("alpha"), kNow, 10, nullptr, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);

    results.count = 0;
    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("beta"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(ViewOf(results.items[0].title), "beta.txt");
}

TEST_F(IndexTest, RemovedEntryDisappearsFromSearch) {
    const spot_index_entry entry = MakeEntry(31, SPOT_ITEM_FOLDER, "Projects", "C:/Projects");
    ASSERT_EQ(spot_index_upsert(index, &entry, 1), SPOT_OK);
    ASSERT_EQ(spot_index_remove(index, 31), SPOT_OK);

    EXPECT_EQ(spot_index_count(index), 0u);
    EXPECT_EQ(spot_index_search(index, spot_str_from_cstr("projects"), kNow, 10, nullptr, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
    EXPECT_EQ(spot_index_remove(index, 31), SPOT_ERR_NOT_FOUND);
}

TEST_F(IndexTest, ClearEmptiesMetadataAndFts) {
    const spot_index_entry entries[] = {
        MakeEntry(41, SPOT_ITEM_FILE, "one.txt", "C:/Docs/one.txt"),
        MakeEntry(42, SPOT_ITEM_FILE, "two.txt", "C:/Docs/two.txt"),
    };
    ASSERT_EQ(spot_index_upsert(index, entries, 2), SPOT_OK);
    ASSERT_EQ(spot_index_clear(index), SPOT_OK);
    EXPECT_EQ(spot_index_count(index), 0u);

    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("one"), kNow, 10, nullptr, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST_F(IndexTest, EntrySurvivesReopen) {
    const spot_index_entry entry = MakeEntry(51, SPOT_ITEM_FILE, "persisted.txt", "C:/Docs/persisted.txt");
    ASSERT_EQ(spot_index_upsert(index, &entry, 1), SPOT_OK);

    spot_index_destroy(index);
    index = spot_index_open(database_.string().c_str());
    ASSERT_NE(index, nullptr);
    ASSERT_EQ(spot_index_count(index), 1u);

    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("persist"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 51u);
}

TEST_F(IndexTest, LimitCapsResultCount) {
    const spot_index_entry entries[] = {
        MakeEntry(61, SPOT_ITEM_FILE, "note-a.txt", "C:/Docs/note-a.txt"),
        MakeEntry(62, SPOT_ITEM_FILE, "note-b.txt", "C:/Docs/note-b.txt"),
        MakeEntry(63, SPOT_ITEM_FILE, "note-c.txt", "C:/Docs/note-c.txt"),
    };
    ASSERT_EQ(spot_index_upsert(index, entries, 3), SPOT_OK);

    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("note"), kNow, 2, nullptr, &results), SPOT_OK);
    EXPECT_EQ(results.count, 2u);
}

TEST_F(IndexTest, CancelledSearchReturnsCancelled) {
    const spot_index_entry entry = MakeEntry(71, SPOT_ITEM_FILE, "cancel.txt", "C:/Docs/cancel.txt");
    ASSERT_EQ(spot_index_upsert(index, &entry, 1), SPOT_OK);

    spot_cancel_source* cancel = spot_cancel_source_create();
    ASSERT_NE(cancel, nullptr);
    spot_cancel_source_cancel(cancel);

    const spot_status status = spot_index_search(index, spot_str_from_cstr("cancel"), kNow, 10, cancel, &results);
    EXPECT_EQ(status, SPOT_ERR_CANCELLED);
    EXPECT_EQ(results.count, 0u);
    spot_cancel_source_release(cancel);
}

TEST_F(IndexTest, PunctuationOnlyQueryYieldsNothing) {
    const spot_index_entry entry = MakeEntry(81, SPOT_ITEM_FILE, "plain.txt", "C:/Docs/plain.txt");
    ASSERT_EQ(spot_index_upsert(index, &entry, 1), SPOT_OK);

    EXPECT_EQ(spot_index_search(index, spot_str_from_cstr("---"), kNow, 10, nullptr, &results), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
}

TEST_F(IndexTest, InvalidArgumentsAreRejected) {
    EXPECT_EQ(spot_index_upsert(index, nullptr, 1), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_index_upsert(nullptr, nullptr, 0), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_index_remove(index, 0), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_index_search(nullptr, spot_str_from_cstr("x"), kNow, 10, nullptr, &results),
              SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_index_search(index, spot_str_from_cstr("x"), kNow, 10, nullptr, nullptr), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_index_schema_version(index, nullptr), SPOT_ERR_INVALID_ARGUMENT);

    spot_index_entry bogus{};
    bogus.id = 0;
    EXPECT_EQ(spot_index_upsert(index, &bogus, 1), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_index_count(index), 0u);
}

TEST(IndexOpenTest, MissingPathReturnsNull) {
    EXPECT_EQ(spot_index_open(nullptr), nullptr);
    EXPECT_EQ(spot_index_open(""), nullptr);
}

TEST_F(IndexTest, ReplacingAppKindUpdatesRenamedAppsAndRemovesStaleRows) {
    const spot_index_entry old_entries[] = {
        MakeEntry(31, SPOT_ITEM_APP, "Retired App", "C:/retired.exe"),
        MakeEntry(32, SPOT_ITEM_APP, "Former Name", "C:/still-here.exe"),
        MakeEntry(33, SPOT_ITEM_FILE, "Kept document", "C:/kept.txt"),
    };
    ASSERT_EQ(spot_index_upsert(index, old_entries, std::size(old_entries)), SPOT_OK);
    const spot_index_entry new_entries[] = {
        MakeEntry(32, SPOT_ITEM_APP, "Renamed App", "C:/still-here.exe"),
        MakeEntry(34, SPOT_ITEM_APP, "Installed App", "C:/installed.exe"),
    };
    ASSERT_EQ(spot_index_replace_kind(index, SPOT_ITEM_APP, new_entries, std::size(new_entries)), SPOT_OK);
    EXPECT_EQ(spot_index_count(index), 3u);

    const auto search = [&](const char* query) {
        spot_result_list_clear(&results);
        return spot_index_search(index, spot_str_from_cstr(query), kNow, 10, nullptr, &results);
    };
    ASSERT_EQ(search("retired"), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
    ASSERT_EQ(search("former"), SPOT_OK);
    EXPECT_EQ(results.count, 0u);
    ASSERT_EQ(search("renamed"), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 32u);
    ASSERT_EQ(search("installed"), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 34u);

    ASSERT_EQ(spot_index_replace_kind(index, SPOT_ITEM_APP, nullptr, 0), SPOT_OK);
    ASSERT_EQ(search("kept"), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(spot_index_count(index), 1u);
    EXPECT_EQ(results.items[0].kind, SPOT_ITEM_FILE);
}

class IndexMigrationTest : public ::testing::Test {
  protected:
    void SetUp() override {
        const auto stamp = std::to_string(::testing::UnitTest::GetInstance()->random_seed());
        database_ =
            std::filesystem::temp_directory_path() /
            ("spot_index_migration_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" + stamp + ".db");
        RemoveDatabase();
    }
    void TearDown() override {
        RemoveDatabase();
    }
    void RemoveDatabase() const {
        std::error_code error;
        std::filesystem::remove(database_, error);
        std::filesystem::remove(database_.string() + "-wal", error);
        std::filesystem::remove(database_.string() + "-shm", error);
    }
    void Exec(const char* sql) {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open(database_.string().c_str(), &db), SQLITE_OK);
        char* message = nullptr;
        const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &message);
        const std::string error = message != nullptr ? message : "";
        sqlite3_free(message);
        sqlite3_close(db);
        ASSERT_EQ(rc, SQLITE_OK) << error;
    }
    std::string QueryText(const char* sql) {
        sqlite3* db = nullptr;
        EXPECT_EQ(sqlite3_open_v2(database_.string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
        sqlite3_stmt* stmt = nullptr;
        std::string value;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
            if (const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)); text != nullptr) {
                value = text;
            }
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return value;
    }
    void CreateVersionOneDatabase(const char* version) {
        Exec("CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
             "CREATE TABLE items (id INTEGER PRIMARY KEY, kind INTEGER NOT NULL, title TEXT NOT NULL,"
             " subtitle TEXT NOT NULL DEFAULT '', target TEXT NOT NULL, keywords TEXT NOT NULL DEFAULT '',"
             " size_bytes INTEGER NOT NULL DEFAULT 0, mtime_unix INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX idx_items_target ON items(target);"
             "CREATE VIRTUAL TABLE items_fts USING fts5(title, subtitle, keywords, target,"
             " content='items', content_rowid='id', tokenize='unicode61 remove_diacritics 2');"
             "CREATE TRIGGER items_after_insert AFTER INSERT ON items BEGIN"
             " INSERT INTO items_fts(rowid, title, subtitle, keywords, target)"
             " VALUES (new.id, new.title, new.subtitle, new.keywords, new.target); END;"
             "CREATE TRIGGER items_after_delete AFTER DELETE ON items BEGIN"
             " INSERT INTO items_fts(items_fts, rowid, title, subtitle, keywords, target)"
             " VALUES ('delete', old.id, old.title, old.subtitle, old.keywords, old.target); END;"
             "CREATE TRIGGER items_after_update AFTER UPDATE ON items BEGIN"
             " INSERT INTO items_fts(items_fts, rowid, title, subtitle, keywords, target)"
             " VALUES ('delete', old.id, old.title, old.subtitle, old.keywords, old.target);"
             " INSERT INTO items_fts(rowid, title, subtitle, keywords, target)"
             " VALUES (new.id, new.title, new.subtitle, new.keywords, new.target); END;"
             "INSERT INTO items (id, kind, title, subtitle, target, keywords, size_bytes, mtime_unix)"
             " VALUES (77, 2, 'persisted.txt', 'C:/Docs', 'C:/Docs/persisted.txt', '', 12, 0);");
        const std::string statement = std::string("INSERT INTO meta VALUES('schema_version', '") + version + "');";
        Exec(statement.c_str());
    }
    std::filesystem::path database_;
};

TEST_F(IndexMigrationTest, MigratesVersionOneWithoutLosingEntries) {
    CreateVersionOneDatabase("1");
    spot_index* index = spot_index_open(database_.string().c_str());
    ASSERT_NE(index, nullptr);
    std::uint32_t version = 0;
    ASSERT_EQ(spot_index_schema_version(index, &version), SPOT_OK);
    EXPECT_EQ(version, 2u);
    EXPECT_EQ(spot_index_count(index), 1u);

    spot_result_list results{};
    spot_result_list_init(&results);
    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("persist"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 77u);
    EXPECT_EQ(ViewOf(results.items[0].title), "persisted.txt");
    spot_result_list_free(&results);
    spot_index_destroy(index);
    EXPECT_EQ(QueryText("SELECT value FROM meta WHERE key='schema_version'"), "2");
    EXPECT_EQ(QueryText("SELECT name FROM sqlite_master WHERE type='index' AND name='idx_items_kind'"),
              "idx_items_kind");
}

TEST_F(IndexMigrationTest, RebuildsUnknownOldSchema) {
    CreateVersionOneDatabase("0");
    spot_index* index = spot_index_open(database_.string().c_str());
    ASSERT_NE(index, nullptr);
    std::uint32_t version = 0;
    ASSERT_EQ(spot_index_schema_version(index, &version), SPOT_OK);
    EXPECT_EQ(version, SPOT_INDEX_SCHEMA_VERSION);
    EXPECT_EQ(spot_index_count(index), 0u);
    spot_index_destroy(index);
}

TEST_F(IndexMigrationTest, RefusesFutureSchemaWithoutDestroyingData) {
    CreateVersionOneDatabase("99");
    EXPECT_EQ(spot_index_open(database_.string().c_str()), nullptr);
    EXPECT_EQ(QueryText("SELECT value FROM meta WHERE key='schema_version'"), "99");
    EXPECT_EQ(QueryText("SELECT count(*) FROM items"), "1");
}

TEST_F(IndexTest, ReplacingAppKindRejectsCrossKindCollisionWithoutPruning) {
    const spot_index_entry original[] = {
        MakeEntry(41, SPOT_ITEM_APP, "Old App", "C:/old.exe"),
        MakeEntry(42, SPOT_ITEM_FILE, "Document", "C:/doc.txt"),
    };
    ASSERT_EQ(spot_index_upsert(index, original, std::size(original)), SPOT_OK);
    const auto collision = MakeEntry(42, SPOT_ITEM_APP, "New App", "C:/new.exe");
    EXPECT_EQ(spot_index_replace_kind(index, SPOT_ITEM_APP, &collision, 1), SPOT_ERR_ALREADY_EXISTS);
    EXPECT_EQ(spot_index_replace_kind(index, SPOT_ITEM_APP, &original[1], 1), SPOT_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(spot_index_count(index), 2u);
    ASSERT_EQ(spot_index_search(index, spot_str_from_cstr("old"), kNow, 10, nullptr, &results), SPOT_OK);
    ASSERT_EQ(results.count, 1u);
    EXPECT_EQ(results.items[0].id, 41u);
}
