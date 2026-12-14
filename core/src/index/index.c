#include "spot/index/index.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include <sqlite3.h>

#include "spot/common/log.h"
#include "spot/search/matcher.h"
#include "spot/search/scorer.h"

/*
 * L2 索引：SQLite + FTS5。
 *
 * 边界（见 docs/architecture/boundaries.md 第 6 节）：
 *   - 只有本模块可以写库：写连接 + writer_lock 串行化，批量写入走单事务；
 *   - 读连接按需创建并放进空闲池，同一连接不会跨线程并发使用；
 *   - 元数据表与 FTS5 虚表由触发器在同一事务内保持一致；
 *   - 库中只存元数据，不存任何用户可见文案。
 */

enum {
    SPOT_INDEX_BUSY_TIMEOUT_MS = 3000,
    SPOT_INDEX_MAX_IDLE_READERS = 2,
    SPOT_INDEX_ARENA_BLOCK_BYTES = 4096,
    /* 每执行这么多条 FTS5 指令检查一次取消。 */
    SPOT_INDEX_PROGRESS_STEPS = 512
};

/* 结果字符串的只读缓冲：块之间用链表串起来，扩容不影响已发出的指针。 */
typedef struct spot_index_arena {
    struct spot_index_arena* next;
    size_t used;
    size_t capacity;
    char* data;
} spot_index_arena;

typedef struct spot_index_reader {
    sqlite3* db;
    spot_index_arena* arena;
    struct spot_index_reader* next;
} spot_index_reader;

struct spot_index {
    char* path;
    sqlite3* writer;
    SRWLOCK writer_lock;
    SRWLOCK readers_lock;
    spot_index_reader* idle_readers;
    size_t idle_count;
};

static const char* const kDropSql[] = {
    "DROP TABLE IF EXISTS items_fts",
    "DROP TABLE IF EXISTS items",
    "DROP TABLE IF EXISTS meta",
};

static const char* const kCreateSql[] = {
    "CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID",
    "CREATE TABLE IF NOT EXISTS items ("
    "  id INTEGER PRIMARY KEY,"
    "  kind INTEGER NOT NULL,"
    "  title TEXT NOT NULL,"
    "  subtitle TEXT NOT NULL DEFAULT '',"
    "  target TEXT NOT NULL,"
    "  keywords TEXT NOT NULL DEFAULT '',"
    "  size_bytes INTEGER NOT NULL DEFAULT 0,"
    "  mtime_unix INTEGER NOT NULL DEFAULT 0"
    ")",
    "CREATE INDEX IF NOT EXISTS idx_items_target ON items(target)",
    "CREATE INDEX IF NOT EXISTS idx_items_kind ON items(kind)",
    "CREATE VIRTUAL TABLE IF NOT EXISTS items_fts USING fts5("
    "  title, subtitle, keywords, target,"
    "  content='items',"
    "  content_rowid='id',"
    "  tokenize='unicode61 remove_diacritics 2'"
    ")",
    "CREATE TRIGGER IF NOT EXISTS items_after_insert AFTER INSERT ON items BEGIN"
    "  INSERT INTO items_fts(rowid, title, subtitle, keywords, target)"
    "  VALUES (new.id, new.title, new.subtitle, new.keywords, new.target);"
    "END",
    "CREATE TRIGGER IF NOT EXISTS items_after_delete AFTER DELETE ON items BEGIN"
    "  INSERT INTO items_fts(items_fts, rowid, title, subtitle, keywords, target)"
    "  VALUES ('delete', old.id, old.title, old.subtitle, old.keywords, old.target);"
    "END",
    "CREATE TRIGGER IF NOT EXISTS items_after_update AFTER UPDATE ON items BEGIN"
    "  INSERT INTO items_fts(items_fts, rowid, title, subtitle, keywords, target)"
    "  VALUES ('delete', old.id, old.title, old.subtitle, old.keywords, old.target);"
    "  INSERT INTO items_fts(rowid, title, subtitle, keywords, target)"
    "  VALUES (new.id, new.title, new.subtitle, new.keywords, new.target);"
    "END",
};

static const char* const kUpsertSql =
    "INSERT INTO items (id, kind, title, subtitle, target, keywords, size_bytes, mtime_unix)"
    " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)"
    " ON CONFLICT(id) DO UPDATE SET"
    "  kind = excluded.kind,"
    "  title = excluded.title,"
    "  subtitle = excluded.subtitle,"
    "  target = excluded.target,"
    "  keywords = excluded.keywords,"
    "  size_bytes = excluded.size_bytes,"
    "  mtime_unix = excluded.mtime_unix"
    " WHERE items.kind IS NOT excluded.kind OR items.title IS NOT excluded.title"
    " OR items.subtitle IS NOT excluded.subtitle OR items.target IS NOT excluded.target"
    " OR items.keywords IS NOT excluded.keywords OR items.size_bytes IS NOT excluded.size_bytes"
    " OR items.mtime_unix IS NOT excluded.mtime_unix";

static const char* const kSearchSql = "SELECT i.id, i.kind, i.title, i.subtitle, i.target, i.mtime_unix,"
                                      "       bm25(items_fts, 8.0, 3.0, 2.0, 1.0) AS rank"
                                      "  FROM items_fts JOIN items AS i ON i.id = items_fts.rowid"
                                      " WHERE items_fts MATCH ?1"
                                      " ORDER BY rank LIMIT ?2";

static spot_status status_from_sqlite(int rc) {
    switch (rc & 0xFF) {
    case SQLITE_OK:
    case SQLITE_ROW:
    case SQLITE_DONE:
        return SPOT_OK;
    case SQLITE_NOMEM:
        return SPOT_ERR_OUT_OF_MEMORY;
    case SQLITE_INTERRUPT:
        return SPOT_ERR_CANCELLED;
    case SQLITE_CONSTRAINT:
        return SPOT_ERR_ALREADY_EXISTS;
    case SQLITE_CANTOPEN:
    case SQLITE_READONLY:
    case SQLITE_IOERR:
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
    case SQLITE_FULL:
        return SPOT_ERR_IO;
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
        return SPOT_ERR_PARSE;
    default:
        return SPOT_ERR_INTERNAL;
    }
}

static spot_status exec_one(sqlite3* db, const char* sql) {
    char* message = NULL;
    const int rc = sqlite3_exec(db, sql, NULL, NULL, &message);
    if (rc != SQLITE_OK) {
        SPOT_LOG_WARN("SQLite 执行失败（%d）：%s；SQL=%s", rc, message != NULL ? message : sqlite3_errmsg(db), sql);
    }
    sqlite3_free(message);
    return status_from_sqlite(rc);
}

static spot_status exec_all(sqlite3* db, const char* const* sqls, size_t count) {
    size_t i;

    for (i = 0; i < count; ++i) {
        const spot_status status = exec_one(db, sqls[i]);
        if (!spot_status_ok(status)) {
            return status;
        }
    }
    return SPOT_OK;
}

static spot_status begin_transaction(sqlite3* db) {
    return exec_one(db, "BEGIN IMMEDIATE");
}

static spot_status commit_transaction(sqlite3* db) {
    return exec_one(db, "COMMIT");
}

static void rollback_transaction(sqlite3* db) {
    (void)exec_one(db, "ROLLBACK");
}

static void bind_text(sqlite3_stmt* stmt, int position, spot_str value) {
    const char* data = value.data != NULL ? value.data : "";
    const size_t len = value.data != NULL ? value.len : 0;
    const int bytes = len > (size_t)INT_MAX ? INT_MAX : (int)len;

    sqlite3_bind_text(stmt, position, data, bytes, SQLITE_TRANSIENT);
}

/* ---------- 结果字符串 arena ---------- */

static void arena_reset(spot_index_arena* arena) {
    while (arena != NULL) {
        spot_index_arena* next = arena->next;
        free(arena->data);
        free(arena);
        arena = next;
    }
}

static char* arena_alloc(spot_index_arena** head, size_t size) {
    spot_index_arena* block = *head;
    char* result;

    if (block == NULL || block->capacity - block->used < size) {
        const size_t capacity = size > SPOT_INDEX_ARENA_BLOCK_BYTES ? size : SPOT_INDEX_ARENA_BLOCK_BYTES;
        block = (spot_index_arena*)calloc(1, sizeof(spot_index_arena));
        if (block == NULL) {
            return NULL;
        }
        block->data = (char*)malloc(capacity);
        if (block->data == NULL) {
            free(block);
            return NULL;
        }
        block->capacity = capacity;
        block->next = *head;
        *head = block;
    }

    result = block->data + block->used;
    block->used += size;
    return result;
}

static int arena_store(spot_index_arena** head, const unsigned char* text, int bytes, spot_str* out) {
    char* copy;

    *out = spot_str_empty();
    if (text == NULL || bytes <= 0) {
        return 1;
    }

    copy = arena_alloc(head, (size_t)bytes);
    if (copy == NULL) {
        return 0;
    }
    memcpy(copy, text, (size_t)bytes);
    *out = spot_str_from(copy, (size_t)bytes);
    return 1;
}

/* ---------- 连接 ---------- */

static spot_status configure_reader(sqlite3* db) {
    (void)sqlite3_busy_timeout(db, SPOT_INDEX_BUSY_TIMEOUT_MS);
    return exec_one(db, "PRAGMA query_only = ON");
}

static spot_index_reader* reader_create(const char* path) {
    spot_index_reader* reader;
    sqlite3* db = NULL;

    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, NULL) != SQLITE_OK) {
        SPOT_LOG_WARN("打开索引读连接失败：%s", db != NULL ? sqlite3_errmsg(db) : "unknown");
        sqlite3_close(db);
        return NULL;
    }
    if (!spot_status_ok(configure_reader(db))) {
        sqlite3_close(db);
        return NULL;
    }

    reader = (spot_index_reader*)calloc(1, sizeof(spot_index_reader));
    if (reader == NULL) {
        sqlite3_close(db);
        return NULL;
    }
    reader->db = db;
    return reader;
}

static void reader_destroy(spot_index_reader* reader) {
    if (reader == NULL) {
        return;
    }
    arena_reset(reader->arena);
    sqlite3_close(reader->db);
    free(reader);
}

static spot_index_reader* reader_acquire(spot_index* index) {
    spot_index_reader* reader;

    AcquireSRWLockExclusive(&index->readers_lock);
    reader = index->idle_readers;
    if (reader != NULL) {
        index->idle_readers = reader->next;
        --index->idle_count;
        reader->next = NULL;
    }
    ReleaseSRWLockExclusive(&index->readers_lock);

    if (reader != NULL) {
        arena_reset(reader->arena);
        reader->arena = NULL;
        return reader;
    }
    /* 没有空闲连接就从同一个文件新开一个：读写互不阻塞（WAL）。 */
    return reader_create(index->path);
}

static void reader_release(spot_index* index, spot_index_reader* reader) {
    if (reader == NULL) {
        return;
    }

    AcquireSRWLockExclusive(&index->readers_lock);
    if (index->idle_count < SPOT_INDEX_MAX_IDLE_READERS) {
        reader->next = index->idle_readers;
        index->idle_readers = reader;
        ++index->idle_count;
        reader = NULL;
    }
    ReleaseSRWLockExclusive(&index->readers_lock);

    reader_destroy(reader);
}

static spot_status open_writer(spot_index* index) {
    const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX;
    spot_status status;

    if (sqlite3_open_v2(index->path, &index->writer, flags, NULL) != SQLITE_OK) {
        SPOT_LOG_ERROR("打开索引数据库失败：%s", index->writer != NULL ? sqlite3_errmsg(index->writer) : "unknown");
        sqlite3_close(index->writer);
        index->writer = NULL;
        return SPOT_ERR_IO;
    }
    (void)sqlite3_busy_timeout(index->writer, SPOT_INDEX_BUSY_TIMEOUT_MS);

    status = exec_one(index->writer, "PRAGMA journal_mode = WAL");
    if (!spot_status_ok(status)) {
        return status;
    }
    return exec_one(index->writer, "PRAGMA synchronous = NORMAL");
}

static spot_status read_schema_version(sqlite3* db, uint32_t* out_version) {
    sqlite3_stmt* stmt = NULL;
    spot_status status = SPOT_ERR_NOT_FOUND;
    int rc;

    *out_version = 0;
    rc = sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key = 'schema_version'", -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        /* meta 表还不存在：视为全新数据库。 */
        return SPOT_ERR_NOT_FOUND;
    }
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(stmt, 0);
        if (text != NULL) {
            *out_version = (uint32_t)strtoul((const char*)text, NULL, 10);
        }
        status = SPOT_OK;
    }
    sqlite3_finalize(stmt);
    return status;
}

static spot_status write_schema_version_value(sqlite3* db, uint32_t version) {
    sqlite3_stmt* stmt = NULL;
    spot_status status;
    char buffer[16];

    status = status_from_sqlite(sqlite3_prepare_v2(db,
                                                   "INSERT INTO meta (key, value) VALUES ('schema_version', ?1)"
                                                   " ON CONFLICT(key) DO UPDATE SET value = excluded.value",
                                                   -1, &stmt, NULL));
    if (!spot_status_ok(status)) {
        return status;
    }

    (void)snprintf(buffer, sizeof(buffer), "%u", (unsigned)version);
    bind_text(stmt, 1, spot_str_from_cstr(buffer));

    status = status_from_sqlite(sqlite3_step(stmt));
    sqlite3_finalize(stmt);
    return status;
}

static spot_status write_schema_version(sqlite3* db) {
    return write_schema_version_value(db, SPOT_INDEX_SCHEMA_VERSION);
}

static spot_status create_latest_schema(sqlite3* db) {
    spot_status status = exec_all(db, kDropSql, sizeof(kDropSql) / sizeof(kDropSql[0]));
    if (spot_status_ok(status)) {
        status = exec_all(db, kCreateSql, sizeof(kCreateSql) / sizeof(kCreateSql[0]));
        if (!spot_status_ok(status) && strstr(sqlite3_errmsg(db), "fts5") != NULL) {
            /* 当前链接的 SQLite 没有编入 FTS5：这是构建问题，不是数据问题。 */
            status = SPOT_ERR_UNSUPPORTED;
        }
    }
    if (spot_status_ok(status)) {
        status = write_schema_version(db);
    }
    return status;
}

/*
 * 迁移脚本随版本号递增：从 v1 起逐级升级，全部在调用方的事务内执行。
 * 每一级只允许追加/重建可推导结构，不删除已有条目数据。
 */
static spot_status migrate_schema(sqlite3* db, uint32_t from_version) {
    spot_status status = SPOT_OK;
    uint32_t version = from_version;

    if (version == 1) {
        status = exec_one(db, "CREATE INDEX IF NOT EXISTS idx_items_kind ON items(kind)");
        if (spot_status_ok(status)) {
            version = 2;
            status = write_schema_version_value(db, version);
        }
    }
    if (spot_status_ok(status) && version != SPOT_INDEX_SCHEMA_VERSION) {
        status = SPOT_ERR_PARSE;
    }
    return status;
}

static spot_status ensure_schema(spot_index* index) {
    uint32_t version = 0;
    spot_status status;

    status = read_schema_version(index->writer, &version);
    if (spot_status_ok(status) && version == SPOT_INDEX_SCHEMA_VERSION) {
        return SPOT_OK;
    }
    if (spot_status_ok(status) && version > SPOT_INDEX_SCHEMA_VERSION) {
        /* 禁止破坏性降级：旧程序不能悄悄清空新版本写入的索引。 */
        SPOT_LOG_ERROR("索引 schema 版本 %u 高于当前支持的 %u，拒绝打开", (unsigned)version,
                       (unsigned)SPOT_INDEX_SCHEMA_VERSION);
        return SPOT_ERR_UNSUPPORTED;
    }

    /* 有版本的旧库先尝试迁移脚本；迁移失败或无法识别的旧库重建。 */
    if (spot_status_ok(status) && version >= 1) {
        status = begin_transaction(index->writer);
        if (!spot_status_ok(status)) {
            return status;
        }
        const spot_status migrated = migrate_schema(index->writer, version);
        if (spot_status_ok(migrated)) {
            SPOT_LOG_INFO("索引 schema 已从版本 %u 迁移到 %u", (unsigned)version, (unsigned)SPOT_INDEX_SCHEMA_VERSION);
            return commit_transaction(index->writer);
        }
        rollback_transaction(index->writer);
        SPOT_LOG_WARN("索引 schema 迁移 %u→%u 失败（%s），重建索引", (unsigned)version,
                      (unsigned)SPOT_INDEX_SCHEMA_VERSION, spot_status_name(migrated));
    }

    status = begin_transaction(index->writer);
    if (!spot_status_ok(status)) {
        return status;
    }
    if (spot_status_ok(read_schema_version(index->writer, &version))) {
        SPOT_LOG_WARN("索引 schema 版本 %u 与当前 %u 不一致，重建索引", (unsigned)version,
                      (unsigned)SPOT_INDEX_SCHEMA_VERSION);
    }
    status = create_latest_schema(index->writer);
    if (spot_status_ok(status)) {
        return commit_transaction(index->writer);
    }
    rollback_transaction(index->writer);
    return status;
}

/* ---------- 生命周期 ---------- */

spot_index* spot_index_open(const char* utf8_path) {
    spot_index* index;
    spot_status status;

    if (utf8_path == NULL || utf8_path[0] == '\0') {
        return NULL;
    }

    index = (spot_index*)calloc(1, sizeof(spot_index));
    if (index == NULL) {
        return NULL;
    }

    {
        const size_t len = strlen(utf8_path);
        index->path = (char*)malloc(len + 1);
        if (index->path == NULL) {
            free(index);
            return NULL;
        }
        memcpy(index->path, utf8_path, len + 1);
    }

    InitializeSRWLock(&index->writer_lock);
    InitializeSRWLock(&index->readers_lock);

    status = open_writer(index);
    if (spot_status_ok(status)) {
        status = ensure_schema(index);
    }

    if (!spot_status_ok(status)) {
        SPOT_LOG_ERROR("索引初始化失败（%s）：%s", spot_status_name(status), utf8_path);
        spot_index_destroy(index);
        return NULL;
    }
    return index;
}

void spot_index_destroy(spot_index* index) {
    spot_index_reader* reader;

    if (index == NULL) {
        return;
    }

    AcquireSRWLockExclusive(&index->readers_lock);
    reader = index->idle_readers;
    index->idle_readers = NULL;
    index->idle_count = 0;
    ReleaseSRWLockExclusive(&index->readers_lock);

    while (reader != NULL) {
        spot_index_reader* next = reader->next;
        reader_destroy(reader);
        reader = next;
    }

    /* 写连接必须先于路径释放：关闭时仍要用到库文件信息。 */
    if (index->writer != NULL) {
        sqlite3_close(index->writer);
    }
    free(index->path);
    free(index);
}

/* ---------- 写入 ---------- */

static spot_status write_entries(sqlite3* db, const spot_index_entry* entries, size_t count) {
    sqlite3_stmt* stmt = NULL;
    spot_status status = status_from_sqlite(sqlite3_prepare_v2(db, kUpsertSql, -1, &stmt, NULL));
    for (size_t i = 0; spot_status_ok(status) && i < count; ++i) {
        const spot_index_entry* entry = &entries[i];
        if (entry->id == 0) {
            status = SPOT_ERR_INVALID_ARGUMENT;
            break;
        }
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)entry->id);
        sqlite3_bind_int(stmt, 2, (int)entry->kind);
        bind_text(stmt, 3, entry->title);
        bind_text(stmt, 4, entry->subtitle);
        bind_text(stmt, 5, entry->target);
        bind_text(stmt, 6, entry->keywords);
        sqlite3_bind_int64(stmt, 7, (sqlite3_int64)entry->size_bytes);
        sqlite3_bind_int64(stmt, 8, (sqlite3_int64)entry->mtime_unix);
        status = status_from_sqlite(sqlite3_step(stmt));
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
    }
    sqlite3_finalize(stmt);
    return status;
}

static spot_status finish_transaction(sqlite3* db, spot_status status) {
    if (spot_status_ok(status)) {
        status = commit_transaction(db);
    }
    if (!spot_status_ok(status)) {
        rollback_transaction(db);
    }
    return status;
}

spot_status spot_index_upsert(spot_index* index, const spot_index_entry* entries, size_t count) {
    if (index == NULL || (count > 0 && entries == NULL)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (count == 0) {
        return SPOT_OK;
    }
    AcquireSRWLockExclusive(&index->writer_lock);
    spot_status status = begin_transaction(index->writer);
    if (spot_status_ok(status)) {
        status = finish_transaction(index->writer, write_entries(index->writer, entries, count));
    }
    ReleaseSRWLockExclusive(&index->writer_lock);
    return status;
}

static spot_status prune_kind(sqlite3* db, spot_item_kind kind, const spot_index_entry* entries, size_t count) {
    static const char setup[] = "CREATE TEMP TABLE IF NOT EXISTS refresh_ids (id INTEGER PRIMARY KEY);"
                                "DELETE FROM refresh_ids;";
    spot_status status = status_from_sqlite(sqlite3_exec(db, setup, NULL, NULL, NULL));
    sqlite3_stmt* ids = NULL;
    if (spot_status_ok(status)) {
        status = status_from_sqlite(sqlite3_prepare_v2(db, "INSERT INTO refresh_ids VALUES (?1)", -1, &ids, NULL));
    }
    for (size_t i = 0; spot_status_ok(status) && i < count; ++i) {
        sqlite3_bind_int64(ids, 1, (sqlite3_int64)entries[i].id);
        status = status_from_sqlite(sqlite3_step(ids));
        sqlite3_reset(ids);
    }
    sqlite3_finalize(ids);

    sqlite3_stmt* conflicting = NULL;
    if (spot_status_ok(status)) {
        status = status_from_sqlite(sqlite3_prepare_v2(
            db, "SELECT 1 FROM items JOIN refresh_ids USING(id) WHERE kind != ?1 LIMIT 1", -1, &conflicting, NULL));
    }
    if (spot_status_ok(status)) {
        sqlite3_bind_int(conflicting, 1, (int)kind);
        const int result = sqlite3_step(conflicting);
        status = result == SQLITE_ROW ? SPOT_ERR_ALREADY_EXISTS : status_from_sqlite(result);
    }
    sqlite3_finalize(conflicting);

    sqlite3_stmt* prune = NULL;
    if (spot_status_ok(status)) {
        status = status_from_sqlite(sqlite3_prepare_v2(
            db, "DELETE FROM items WHERE kind = ?1 AND id NOT IN (SELECT id FROM refresh_ids)", -1, &prune, NULL));
    }
    if (spot_status_ok(status)) {
        sqlite3_bind_int(prune, 1, (int)kind);
        status = status_from_sqlite(sqlite3_step(prune));
    }
    sqlite3_finalize(prune);
    return status;
}

spot_status spot_index_replace_kind(spot_index* index, spot_item_kind kind, const spot_index_entry* entries,
                                    size_t count) {
    if (index == NULL || (count > 0 && entries == NULL)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].kind != kind || entries[i].id == 0) {
            return SPOT_ERR_INVALID_ARGUMENT;
        }
    }
    AcquireSRWLockExclusive(&index->writer_lock);
    spot_status status = begin_transaction(index->writer);
    if (spot_status_ok(status)) {
        status = prune_kind(index->writer, kind, entries, count);
        if (spot_status_ok(status)) {
            status = write_entries(index->writer, entries, count);
        }
        status = finish_transaction(index->writer, status);
    }
    ReleaseSRWLockExclusive(&index->writer_lock);
    return status;
}

spot_status spot_index_remove(spot_index* index, uint64_t id) {
    spot_status status;
    sqlite3_stmt* stmt = NULL;

    if (index == NULL || id == 0) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    AcquireSRWLockExclusive(&index->writer_lock);

    status = status_from_sqlite(sqlite3_prepare_v2(index->writer, "DELETE FROM items WHERE id = ?1", -1, &stmt, NULL));
    if (spot_status_ok(status)) {
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
        status = status_from_sqlite(sqlite3_step(stmt));
        if (spot_status_ok(status)) {
            status = sqlite3_changes(index->writer) > 0 ? SPOT_OK : SPOT_ERR_NOT_FOUND;
        }
    }
    if (stmt != NULL) {
        sqlite3_finalize(stmt);
    }

    ReleaseSRWLockExclusive(&index->writer_lock);
    return status;
}

spot_status spot_index_clear(spot_index* index) {
    spot_status status;

    if (index == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    AcquireSRWLockExclusive(&index->writer_lock);

    status = begin_transaction(index->writer);
    if (spot_status_ok(status)) {
        status = exec_one(index->writer, "DELETE FROM items");
    }
    if (spot_status_ok(status)) {
        /* 外部内容表必须显式清空，否则残留旧 token。 */
        status = exec_one(index->writer, "INSERT INTO items_fts(items_fts) VALUES('delete-all')");
    }
    if (spot_status_ok(status)) {
        status = commit_transaction(index->writer);
    }
    if (!spot_status_ok(status)) {
        rollback_transaction(index->writer);
    }

    ReleaseSRWLockExclusive(&index->writer_lock);
    return status;
}

size_t spot_index_count(spot_index* index) {
    sqlite3_stmt* stmt = NULL;
    size_t count = 0;

    if (index == NULL) {
        return 0;
    }

    AcquireSRWLockExclusive(&index->writer_lock);
    if (sqlite3_prepare_v2(index->writer, "SELECT count(*) FROM items", -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const sqlite3_int64 value = sqlite3_column_int64(stmt, 0);
            count = value > 0 ? (size_t)value : 0;
        }
        sqlite3_finalize(stmt);
    }
    ReleaseSRWLockExclusive(&index->writer_lock);
    return count;
}

spot_status spot_index_schema_version(spot_index* index, uint32_t* out_version) {
    spot_status status;

    if (index == NULL || out_version == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    AcquireSRWLockExclusive(&index->writer_lock);
    status = read_schema_version(index->writer, out_version);
    ReleaseSRWLockExclusive(&index->writer_lock);
    return status;
}

/* ---------- 检索 ---------- */

static int is_space_byte(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* 至少要有一个可检索字节，否则 FTS5 会因为空短语报语法错误。 */
static int token_has_searchable_byte(const char* data, size_t len) {
    size_t i;

    for (i = 0; i < len; ++i) {
        const unsigned char byte = (unsigned char)data[i];
        if ((byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
            byte >= 0x80) {
            return 1;
        }
    }
    return 0;
}

/*
 * 把用户输入转成 FTS5 查询：按空白切词，每个词写成 "token"* 前缀短语，
 * 词与词之间是隐式 AND。引号在短语内需要加倍转义。
 */
static char* build_match_expression(spot_str query) {
    char* out;
    size_t capacity;
    size_t written = 0;
    size_t i = 0;
    int has_token = 0;

    if (spot_str_is_empty(query)) {
        return NULL;
    }
    if (query.len > (SIZE_MAX - 8) / 6) {
        return NULL;
    }
    capacity = query.len * 6 + 8;
    out = (char*)malloc(capacity);
    if (out == NULL) {
        return NULL;
    }

    while (i < query.len) {
        size_t start;
        size_t j;

        while (i < query.len && is_space_byte(query.data[i])) {
            ++i;
        }
        start = i;
        while (i < query.len && !is_space_byte(query.data[i])) {
            ++i;
        }
        if (i == start || !token_has_searchable_byte(query.data + start, i - start)) {
            continue;
        }

        if (has_token) {
            out[written++] = ' ';
        }
        out[written++] = '"';
        for (j = start; j < i; ++j) {
            if (query.data[j] == '"') {
                out[written++] = '"';
            }
            out[written++] = query.data[j];
        }
        out[written++] = '"';
        out[written++] = '*';
        has_token = 1;
    }
    out[written] = '\0';

    if (!has_token) {
        free(out);
        return NULL;
    }
    return out;
}

/* bm25 越小越相关（负值），映射到匹配质量分带；FTS 命中不高于 L1 的精确/前缀。 */
static uint16_t quality_from_rank(double rank) {
    const double magnitude = rank < 0.0 ? -rank : 0.0;
    double quality = 700.0 - magnitude * 20.0;

    if (quality < 300.0) {
        quality = 300.0;
    }
    if (quality > 700.0) {
        quality = 700.0;
    }
    return (uint16_t)quality;
}

static int cancel_progress(void* user) {
    const spot_cancel_source* cancel = (const spot_cancel_source*)user;
    return (cancel != NULL && spot_cancel_source_is_cancelled(cancel)) ? 1 : 0;
}

spot_status spot_index_search(spot_index* index, spot_str query, uint64_t now_unix, size_t limit,
                              const spot_cancel_source* cancel, spot_result_list* out) {
    char* match = NULL;
    spot_index_reader* reader;
    sqlite3_stmt* stmt = NULL;
    spot_status status = SPOT_OK;
    int rc;

    if (index == NULL || out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (limit == 0 || spot_str_is_empty(query)) {
        return SPOT_OK;
    }
    if (cancel != NULL && spot_cancel_source_is_cancelled(cancel)) {
        return SPOT_ERR_CANCELLED;
    }

    match = build_match_expression(query);
    if (match == NULL) {
        /* 全是标点或纯空白：不算错误，只是没有可检索的词。 */
        return SPOT_OK;
    }

    reader = reader_acquire(index);
    if (reader == NULL) {
        free(match);
        return SPOT_ERR_IO;
    }

    rc = sqlite3_prepare_v2(reader->db, kSearchSql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        SPOT_LOG_WARN("FTS5 查询准备失败（%d）：%s", rc, sqlite3_errmsg(reader->db));
        status = SPOT_ERR_INTERNAL;
        goto done;
    }

    sqlite3_bind_text(stmt, 1, match, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)limit);
    sqlite3_progress_handler(reader->db, SPOT_INDEX_PROGRESS_STEPS, &cancel_progress, (void*)cancel);

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        spot_result result;
        spot_score_input score_input;

        result.id = (uint64_t)sqlite3_column_int64(stmt, 0);
        result.kind = (spot_item_kind)sqlite3_column_int(stmt, 1);
        result.source = SPOT_SOURCE_INDEX;
        result.match = SPOT_MATCH_SUBSTRING;

        if (!arena_store(&reader->arena, sqlite3_column_text(stmt, 2), sqlite3_column_bytes(stmt, 2), &result.title) ||
            !arena_store(&reader->arena, sqlite3_column_text(stmt, 3), sqlite3_column_bytes(stmt, 3),
                         &result.subtitle) ||
            !arena_store(&reader->arena, sqlite3_column_text(stmt, 4), sqlite3_column_bytes(stmt, 4), &result.target)) {
            status = SPOT_ERR_OUT_OF_MEMORY;
            break;
        }

        score_input.match_quality = quality_from_rank(sqlite3_column_double(stmt, 6));
        score_input.use_count = 0;
        score_input.last_used_unix = (uint64_t)sqlite3_column_int64(stmt, 5);
        score_input.source = SPOT_SOURCE_INDEX;
        score_input.pinned = 0;
        result.score = spot_scorer_score(&score_input, now_unix);

        status = spot_result_list_push(out, &result);
        if (!spot_status_ok(status)) {
            break;
        }
    }

    if (spot_status_ok(status)) {
        status = status_from_sqlite(rc);
    }

done:
    if (stmt != NULL) {
        sqlite3_progress_handler(reader->db, 0, NULL, NULL);
        sqlite3_finalize(stmt);
    }
    reader_release(index, reader);
    free(match);

    if (!spot_status_ok(status)) {
        spot_result_list_clear(out);
        return status;
    }

    spot_result_list_sort_by_score(out);
    spot_result_list_dedup_by_id(out);
    spot_result_list_truncate(out, limit);
    return SPOT_OK;
}
