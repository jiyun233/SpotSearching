#include "spot/history/history.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include <sqlite3.h>

#include "spot/common/log.h"

/*
 * 查询历史 / 启动历史：单连接 SQLite。
 *
 * 风格对齐 core/src/index/index.c：
 *   - SQLite 错误码经 status_from_sqlite 映射为既有 spot_status；
 *   - 返回给调用方的字符串复制进只读 arena（块之间链成链表，扩容不影响已发出的指针），
 *     下一次 recent_* 调用整体重置；
 *   - PRAGMA user_version 记录 schema 版本。遇到未来版本（> 1）不做破坏性重建，
 *     直接打开失败（UNSUPPORTED），不修改磁盘上的任何数据。
 */

enum { SPOT_HISTORY_BUSY_TIMEOUT_MS = 3000, SPOT_HISTORY_ARENA_BLOCK_BYTES = 1024, SPOT_HISTORY_SCHEMA_VERSION = 1 };

/* 结果字符串的只读缓冲：块之间用链表串起来，扩容不影响已发出的指针。 */
typedef struct spot_history_arena {
    struct spot_history_arena* next;
    size_t used;
    size_t capacity;
    char* data;
} spot_history_arena;

struct spot_history {
    sqlite3* db;
    SRWLOCK lock;
    spot_history_arena* arena;
};

static const char* const kCreateSql[] = {
    "CREATE TABLE IF NOT EXISTS query_history ("
    "  query TEXT PRIMARY KEY,"
    "  last_used INTEGER NOT NULL,"
    "  count INTEGER NOT NULL"
    ")",
    "CREATE TABLE IF NOT EXISTS launch_history ("
    "  id INTEGER PRIMARY KEY,"
    "  kind INTEGER NOT NULL,"
    "  title TEXT NOT NULL,"
    "  subtitle TEXT NOT NULL,"
    "  target TEXT NOT NULL,"
    "  last_used INTEGER NOT NULL,"
    "  count INTEGER NOT NULL"
    ")",
};

static const char* const kRecordQuerySql = "INSERT INTO query_history (query, last_used, count) VALUES (?1, ?2, 1)"
                                           " ON CONFLICT(query) DO UPDATE SET"
                                           "  last_used = excluded.last_used,"
                                           "  count = query_history.count + 1";

static const char* const kRecordLaunchSql =
    "INSERT INTO launch_history (id, kind, title, subtitle, target, last_used, count)"
    " VALUES (?1, ?2, ?3, ?4, ?5, ?6, 1)"
    " ON CONFLICT(id) DO UPDATE SET"
    "  kind = excluded.kind,"
    "  title = excluded.title,"
    "  subtitle = excluded.subtitle,"
    "  target = excluded.target,"
    "  last_used = excluded.last_used,"
    "  count = launch_history.count + 1";

static const char* const kRecentQueriesSql = "SELECT query, last_used, count FROM query_history"
                                             " ORDER BY last_used DESC, query ASC LIMIT ?1";

static const char* const kRecentLaunchesSql =
    "SELECT id, kind, title, subtitle, target, last_used, count FROM launch_history"
    " ORDER BY last_used DESC, id ASC LIMIT ?1";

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
        SPOT_LOG_WARN("历史库 SQLite 执行失败（%d）：%s；SQL=%s", rc, message != NULL ? message : sqlite3_errmsg(db),
                      sql);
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

static void bind_text(sqlite3_stmt* stmt, int position, spot_str value) {
    const char* data = value.data != NULL ? value.data : "";
    const size_t len = value.data != NULL ? value.len : 0;
    const int bytes = len > (size_t)INT_MAX ? INT_MAX : (int)len;

    sqlite3_bind_text(stmt, position, data, bytes, SQLITE_TRANSIENT);
}

static sqlite3_int64 time_to_sqlite(uint64_t value) {
    return (sqlite3_int64)(value > (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : value);
}

static uint64_t time_from_sqlite(sqlite3_int64 value) {
    return value < 0 ? 0 : (uint64_t)value;
}

static int kind_is_valid(spot_item_kind kind) {
    return kind >= SPOT_ITEM_UNKNOWN && kind <= SPOT_ITEM_AI;
}

/* ---------- 结果字符串 arena ---------- */

static void arena_reset(spot_history_arena** head) {
    spot_history_arena* arena = *head;

    while (arena != NULL) {
        spot_history_arena* next = arena->next;
        free(arena->data);
        free(arena);
        arena = next;
    }
    *head = NULL;
}

static char* arena_alloc(spot_history_arena** head, size_t size) {
    spot_history_arena* block = *head;
    char* result;

    if (block == NULL || block->capacity - block->used < size) {
        const size_t capacity = size > SPOT_HISTORY_ARENA_BLOCK_BYTES ? size : SPOT_HISTORY_ARENA_BLOCK_BYTES;
        block = (spot_history_arena*)calloc(1, sizeof(spot_history_arena));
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

/* 把第 column 列的文本复制进 arena；空文本写出空 spot_str。返回 0 表示内存不足。 */
static int arena_store_column(spot_history_arena** head, sqlite3_stmt* stmt, int column, spot_str* out) {
    const unsigned char* text = sqlite3_column_text(stmt, column);
    const int bytes = sqlite3_column_bytes(stmt, column);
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

/* ---------- schema ---------- */

static spot_status read_user_version(sqlite3* db, int* out_version) {
    sqlite3_stmt* stmt = NULL;
    spot_status status;
    int rc;

    *out_version = 0;
    rc = sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, NULL);
    status = status_from_sqlite(rc);
    if (spot_status_ok(status)) {
        rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            *out_version = sqlite3_column_int(stmt, 0);
        } else {
            status = status_from_sqlite(rc);
        }
    }
    sqlite3_finalize(stmt);
    return status;
}

static spot_status verify_table(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = NULL;
    const int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);

    sqlite3_finalize(stmt);
    if (rc != SQLITE_OK) {
        SPOT_LOG_ERROR("历史库 schema 校验失败：%s", sqlite3_errmsg(db));
        return SPOT_ERR_PARSE;
    }
    return SPOT_OK;
}

static spot_status ensure_schema(spot_history* history) {
    int version = 0;
    spot_status status;

    status = read_user_version(history->db, &version);
    if (!spot_status_ok(status)) {
        return status;
    }
    if (version > SPOT_HISTORY_SCHEMA_VERSION) {
        /* 未来版本：不重建也不迁移，保持磁盘数据原样并拒绝打开。 */
        SPOT_LOG_ERROR("历史库 schema 版本 %d 高于当前 %d，拒绝打开", version, SPOT_HISTORY_SCHEMA_VERSION);
        return SPOT_ERR_UNSUPPORTED;
    }

    status = exec_one(history->db, "PRAGMA journal_mode = WAL");
    if (spot_status_ok(status)) {
        status = exec_one(history->db, "PRAGMA synchronous = NORMAL");
    }
    if (!spot_status_ok(status)) {
        return status;
    }

    status = exec_one(history->db, "BEGIN IMMEDIATE");
    if (!spot_status_ok(status)) {
        return status;
    }
    status = exec_all(history->db, kCreateSql, sizeof(kCreateSql) / sizeof(kCreateSql[0]));
    if (spot_status_ok(status)) {
        status = verify_table(history->db, "SELECT query, last_used, count FROM query_history LIMIT 0");
    }
    if (spot_status_ok(status)) {
        status = verify_table(history->db,
                              "SELECT id, kind, title, subtitle, target, last_used, count FROM launch_history LIMIT 0");
    }
    if (spot_status_ok(status) && version != SPOT_HISTORY_SCHEMA_VERSION) {
        status = exec_one(history->db, "PRAGMA user_version = 1");
    }
    if (spot_status_ok(status)) {
        status = exec_one(history->db, "COMMIT");
    }
    if (!spot_status_ok(status)) {
        (void)exec_one(history->db, "ROLLBACK");
    }
    return status;
}

/* ---------- 生命周期 ---------- */

spot_status spot_history_open_checked(const char* utf8_path, spot_history** out) {
    spot_history* history;
    spot_status status;

    if (out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    *out = NULL;
    if (utf8_path == NULL || utf8_path[0] == '\0') {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    history = (spot_history*)calloc(1, sizeof(spot_history));
    if (history == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    InitializeSRWLock(&history->lock);

    if (sqlite3_open_v2(utf8_path, &history->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        NULL) != SQLITE_OK) {
        SPOT_LOG_ERROR("打开历史数据库失败：%s", history->db != NULL ? sqlite3_errmsg(history->db) : "unknown");
        spot_history_destroy(history);
        return SPOT_ERR_IO;
    }
    (void)sqlite3_busy_timeout(history->db, SPOT_HISTORY_BUSY_TIMEOUT_MS);

    status = ensure_schema(history);
    if (!spot_status_ok(status)) {
        SPOT_LOG_ERROR("历史数据库初始化失败（%s）：%s", spot_status_name(status), utf8_path);
        spot_history_destroy(history);
        return status;
    }
    *out = history;
    return SPOT_OK;
}

spot_history* spot_history_open(const char* utf8_path) {
    spot_history* history = NULL;

    if (!spot_status_ok(spot_history_open_checked(utf8_path, &history))) {
        return NULL;
    }
    return history;
}

void spot_history_destroy(spot_history* history) {
    if (history == NULL) {
        return;
    }
    arena_reset(&history->arena);
    if (history->db != NULL) {
        sqlite3_close(history->db);
    }
    free(history);
}

/* ---------- 写入 ---------- */

spot_status spot_history_record_query(spot_history* history, spot_str query, uint64_t now_unix) {
    sqlite3_stmt* stmt = NULL;
    spot_status status;

    if (history == NULL || spot_str_is_empty(query)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    AcquireSRWLockExclusive(&history->lock);
    status = status_from_sqlite(sqlite3_prepare_v2(history->db, kRecordQuerySql, -1, &stmt, NULL));
    if (spot_status_ok(status)) {
        bind_text(stmt, 1, query);
        sqlite3_bind_int64(stmt, 2, time_to_sqlite(now_unix));
        status = status_from_sqlite(sqlite3_step(stmt));
    }
    sqlite3_finalize(stmt);
    ReleaseSRWLockExclusive(&history->lock);
    return status;
}

spot_status spot_history_record_launch(spot_history* history, uint64_t id, spot_item_kind kind, spot_str title,
                                       spot_str subtitle, spot_str target, uint64_t now_unix) {
    sqlite3_stmt* stmt = NULL;
    spot_status status;

    if (history == NULL || id == 0 || !kind_is_valid(kind)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    AcquireSRWLockExclusive(&history->lock);
    status = status_from_sqlite(sqlite3_prepare_v2(history->db, kRecordLaunchSql, -1, &stmt, NULL));
    if (spot_status_ok(status)) {
        /* id 是任意 64 位值（可能带最高位），按位保留而不是钳制。 */
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
        sqlite3_bind_int(stmt, 2, (int)kind);
        bind_text(stmt, 3, title);
        bind_text(stmt, 4, subtitle);
        bind_text(stmt, 5, target);
        sqlite3_bind_int64(stmt, 6, time_to_sqlite(now_unix));
        status = status_from_sqlite(sqlite3_step(stmt));
    }
    sqlite3_finalize(stmt);
    ReleaseSRWLockExclusive(&history->lock);
    return status;
}

/* ---------- 计数 ---------- */

static spot_status scalar_count(sqlite3* db, const char* sql, size_t* out) {
    sqlite3_stmt* stmt = NULL;
    spot_status status = status_from_sqlite(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL));

    *out = 0;
    if (spot_status_ok(status)) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            const sqlite3_int64 value = sqlite3_column_int64(stmt, 0);
            *out = value > 0 ? (size_t)value : 0;
        } else {
            status = status_from_sqlite(rc);
        }
    }
    sqlite3_finalize(stmt);
    return status;
}

size_t spot_history_query_count(spot_history* history) {
    size_t count = 0;

    if (history == NULL) {
        return 0;
    }
    AcquireSRWLockExclusive(&history->lock);
    if (!spot_status_ok(scalar_count(history->db, "SELECT COUNT(*) FROM query_history", &count))) {
        count = 0;
    }
    ReleaseSRWLockExclusive(&history->lock);
    return count;
}

size_t spot_history_launch_count(spot_history* history) {
    size_t count = 0;

    if (history == NULL) {
        return 0;
    }
    AcquireSRWLockExclusive(&history->lock);
    if (!spot_status_ok(scalar_count(history->db, "SELECT COUNT(*) FROM launch_history", &count))) {
        count = 0;
    }
    ReleaseSRWLockExclusive(&history->lock);
    return count;
}

/* ---------- 最近列表 ---------- */

static sqlite3_int64 limit_to_sqlite(size_t limit) {
    if ((uint64_t)limit > (uint64_t)INT64_MAX) {
        return (sqlite3_int64)INT64_MAX;
    }
    return (sqlite3_int64)limit;
}

/* 按 total 与 limit 算出应返回条数；大于 capacity 时写回所需条数并返回 BUFFER_TOO_SMALL。 */
static spot_status check_capacity(size_t total, size_t limit, size_t capacity, size_t* count) {
    const size_t needed = total < limit ? total : limit;

    *count = needed;
    if (needed > capacity) {
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }
    return SPOT_OK;
}

spot_status spot_history_recent_queries(spot_history* history, size_t limit, spot_history_query* out, size_t capacity,
                                        size_t* count) {
    sqlite3_stmt* stmt = NULL;
    spot_status status;
    size_t total = 0;
    size_t needed;
    size_t written = 0;

    if (history == NULL || count == NULL || (capacity > 0 && out == NULL)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    *count = 0;
    if (limit == 0) {
        return SPOT_OK;
    }

    AcquireSRWLockExclusive(&history->lock);
    /* 上一次借出的字符串从本次调用起一律失效。 */
    arena_reset(&history->arena);

    status = scalar_count(history->db, "SELECT COUNT(*) FROM query_history", &total);
    if (!spot_status_ok(status)) {
        goto release;
    }
    status = check_capacity(total, limit, capacity, count);
    if (!spot_status_ok(status)) {
        goto release;
    }
    needed = *count;
    if (needed == 0) {
        status = SPOT_OK;
        goto release;
    }

    status = status_from_sqlite(sqlite3_prepare_v2(history->db, kRecentQueriesSql, -1, &stmt, NULL));
    if (spot_status_ok(status)) {
        sqlite3_bind_int64(stmt, 1, limit_to_sqlite(limit));
        while (written < needed) {
            const int rc = sqlite3_step(stmt);
            spot_history_query row = {0};
            if (rc == SQLITE_DONE) {
                break;
            }
            if (rc != SQLITE_ROW) {
                status = status_from_sqlite(rc);
                break;
            }
            if (!arena_store_column(&history->arena, stmt, 0, &row.query)) {
                status = SPOT_ERR_OUT_OF_MEMORY;
                break;
            }
            row.last_used_unix = time_from_sqlite(sqlite3_column_int64(stmt, 1));
            row.count = time_from_sqlite(sqlite3_column_int64(stmt, 2));
            out[written++] = row;
        }
    }
    if (spot_status_ok(status)) {
        *count = written;
    } else {
        arena_reset(&history->arena);
    }

release:
    sqlite3_finalize(stmt);
    ReleaseSRWLockExclusive(&history->lock);
    return status;
}

spot_status spot_history_recent_launches(spot_history* history, size_t limit, spot_history_launch* out, size_t capacity,
                                         size_t* count) {
    sqlite3_stmt* stmt = NULL;
    spot_status status;
    size_t total = 0;
    size_t needed;
    size_t written = 0;

    if (history == NULL || count == NULL || (capacity > 0 && out == NULL)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    *count = 0;
    if (limit == 0) {
        return SPOT_OK;
    }

    AcquireSRWLockExclusive(&history->lock);
    arena_reset(&history->arena);

    status = scalar_count(history->db, "SELECT COUNT(*) FROM launch_history", &total);
    if (!spot_status_ok(status)) {
        goto release;
    }
    status = check_capacity(total, limit, capacity, count);
    if (!spot_status_ok(status)) {
        goto release;
    }
    needed = *count;
    if (needed == 0) {
        status = SPOT_OK;
        goto release;
    }

    status = status_from_sqlite(sqlite3_prepare_v2(history->db, kRecentLaunchesSql, -1, &stmt, NULL));
    if (spot_status_ok(status)) {
        sqlite3_bind_int64(stmt, 1, limit_to_sqlite(limit));
        while (written < needed) {
            const int rc = sqlite3_step(stmt);
            spot_history_launch row = {0};
            if (rc == SQLITE_DONE) {
                break;
            }
            if (rc != SQLITE_ROW) {
                status = status_from_sqlite(rc);
                break;
            }
            row.id = (uint64_t)sqlite3_column_int64(stmt, 0);
            row.kind = (spot_item_kind)sqlite3_column_int(stmt, 1);
            if (!arena_store_column(&history->arena, stmt, 2, &row.title) ||
                !arena_store_column(&history->arena, stmt, 3, &row.subtitle) ||
                !arena_store_column(&history->arena, stmt, 4, &row.target)) {
                status = SPOT_ERR_OUT_OF_MEMORY;
                break;
            }
            row.last_used_unix = time_from_sqlite(sqlite3_column_int64(stmt, 5));
            row.count = time_from_sqlite(sqlite3_column_int64(stmt, 6));
            out[written++] = row;
        }
    }
    if (spot_status_ok(status)) {
        *count = written;
    } else {
        arena_reset(&history->arena);
    }

release:
    sqlite3_finalize(stmt);
    ReleaseSRWLockExclusive(&history->lock);
    return status;
}
