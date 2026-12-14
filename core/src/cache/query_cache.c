#include "spot/cache/query_cache.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <sqlite3.h>

#include "spot/common/log.h"
#include "spot/search/scorer.h"

typedef struct cache_entry {
    uint64_t id;
    spot_item_kind kind;
    char* title;
    char* subtitle;
    char* target;
    uint32_t use_count;
    uint64_t last_used_unix;
} cache_entry;

typedef struct cache_record {
    struct cache_record* next;
    char* key;
    size_t key_len;
    cache_entry* entries;
    size_t count;
    size_t capacity;
    uint64_t last_access;
} cache_record;

struct spot_query_cache {
    cache_record** buckets;
    size_t bucket_count;
    size_t record_count;
    size_t max_records;
};

static size_t next_power_of_two(size_t value) {
    size_t result = 16;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

static void entry_release(cache_entry* entry) {
    free(entry->title);
    free(entry->subtitle);
    free(entry->target);
    entry->title = NULL;
    entry->subtitle = NULL;
    entry->target = NULL;
}

static void record_free(cache_record* record) {
    size_t i;

    if (record == NULL) {
        return;
    }
    for (i = 0; i < record->count; ++i) {
        entry_release(&record->entries[i]);
    }
    free(record->entries);
    free(record->key);
    free(record);
}

spot_query_cache* spot_query_cache_create(size_t max_queries) {
    spot_query_cache* cache;

    if (max_queries == 0) {
        max_queries = 256;
    }
    cache = (spot_query_cache*)calloc(1, sizeof(spot_query_cache));
    if (cache == NULL) {
        return NULL;
    }
    cache->max_records = max_queries;
    cache->bucket_count = next_power_of_two(max_queries * 2);
    cache->buckets = (cache_record**)calloc(cache->bucket_count, sizeof(cache_record*));
    if (cache->buckets == NULL) {
        free(cache);
        return NULL;
    }
    return cache;
}

void spot_query_cache_clear(spot_query_cache* cache) {
    size_t i;

    if (cache == NULL) {
        return;
    }
    for (i = 0; i < cache->bucket_count; ++i) {
        cache_record* record = cache->buckets[i];
        while (record != NULL) {
            cache_record* next = record->next;
            record_free(record);
            record = next;
        }
        cache->buckets[i] = NULL;
    }
    cache->record_count = 0;
}

void spot_query_cache_destroy(spot_query_cache* cache) {
    if (cache == NULL) {
        return;
    }
    spot_query_cache_clear(cache);
    free(cache->buckets);
    free(cache);
}

static cache_record* find_record(cache_record* head, spot_str query) {
    spot_str key = spot_str_from(query.data, query.len);

    while (head != NULL) {
        if (head->key_len == query.len && spot_str_eq_ascii_ci(spot_str_from(head->key, head->key_len), key)) {
            return head;
        }
        head = head->next;
    }
    return NULL;
}

static cache_record* find_or_create_record(spot_query_cache* cache, spot_str query, uint64_t now_unix) {
    size_t bucket = spot_str_hash_ascii_ci(query) & (cache->bucket_count - 1);
    cache_record* record = find_record(cache->buckets[bucket], query);

    if (record != NULL) {
        return record;
    }

    record = (cache_record*)calloc(1, sizeof(cache_record));
    if (record == NULL) {
        return NULL;
    }
    record->key = spot_str_dup(query);
    if (record->key == NULL) {
        free(record);
        return NULL;
    }
    record->key_len = query.len;
    record->last_access = now_unix;
    record->next = cache->buckets[bucket];
    cache->buckets[bucket] = record;
    ++cache->record_count;
    return record;
}

static void unlink_record(spot_query_cache* cache, cache_record* target) {
    size_t bucket = spot_str_hash_ascii_ci(spot_str_from(target->key, target->key_len)) & (cache->bucket_count - 1);
    cache_record** cursor = &cache->buckets[bucket];

    while (*cursor != NULL) {
        if (*cursor == target) {
            *cursor = target->next;
            record_free(target);
            --cache->record_count;
            return;
        }
        cursor = &(*cursor)->next;
    }
}

static void evict_lru(spot_query_cache* cache) {
    cache_record* oldest = NULL;
    size_t i;

    for (i = 0; i < cache->bucket_count; ++i) {
        cache_record* record = cache->buckets[i];
        while (record != NULL) {
            if (oldest == NULL || record->last_access < oldest->last_access) {
                oldest = record;
            }
            record = record->next;
        }
    }
    if (oldest != NULL) {
        unlink_record(cache, oldest);
    }
}

spot_status spot_query_cache_record(spot_query_cache* cache, spot_str query, const spot_cache_hit* hit,
                                    uint64_t now_unix) {
    cache_record* record;
    cache_entry* entry = NULL;
    size_t i;

    if (cache == NULL || hit == NULL || hit->id == 0 || spot_str_is_empty(query)) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    record = find_or_create_record(cache, query, now_unix);
    if (record == NULL) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }

    for (i = 0; i < record->count; ++i) {
        if (record->entries[i].id == hit->id) {
            entry = &record->entries[i];
            break;
        }
    }

    if (entry == NULL) {
        if (record->count == record->capacity) {
            size_t next_capacity = record->capacity == 0 ? 4 : record->capacity * 2;
            cache_entry* grown = (cache_entry*)realloc(record->entries, next_capacity * sizeof(cache_entry));
            if (grown == NULL) {
                return SPOT_ERR_OUT_OF_MEMORY;
            }
            record->entries = grown;
            record->capacity = next_capacity;
        }
        entry = &record->entries[record->count];
        memset(entry, 0, sizeof(*entry));
        entry->id = hit->id;
        entry->kind = hit->kind;
        entry->title = spot_str_dup(hit->title);
        entry->subtitle = spot_str_dup(hit->subtitle);
        entry->target = spot_str_dup(hit->target);
        if (entry->title == NULL || entry->subtitle == NULL || entry->target == NULL) {
            entry_release(entry);
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        entry->use_count = hit->use_count;
        entry->last_used_unix = hit->last_used_unix;
        ++record->count;
    } else {
        ++entry->use_count;
        entry->last_used_unix = now_unix;
    }

    record->last_access = now_unix;
    if (cache->record_count > cache->max_records) {
        evict_lru(cache);
    }
    return SPOT_OK;
}

spot_status spot_query_cache_lookup(spot_query_cache* cache, spot_str query, size_t limit, uint64_t now_unix,
                                    spot_result_list* out) {
    cache_record* record;
    size_t bucket;
    size_t i;

    if (cache == NULL || out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (spot_str_is_empty(query) || limit == 0) {
        return SPOT_OK;
    }

    bucket = spot_str_hash_ascii_ci(query) & (cache->bucket_count - 1);
    record = find_record(cache->buckets[bucket], query);
    if (record == NULL) {
        return SPOT_OK;
    }

    record->last_access = now_unix;

    for (i = 0; i < record->count; ++i) {
        const cache_entry* entry = &record->entries[i];
        spot_score_input input;
        spot_result result;

        /* 缓存命中代表用户曾经对该查询做出过选择，按最高匹配质量计分。 */
        input.match_quality = (uint16_t)SPOT_MATCH_QUALITY_MAX;
        input.use_count = entry->use_count;
        input.last_used_unix = entry->last_used_unix;
        input.source = SPOT_SOURCE_CACHE;
        input.pinned = 0;

        result.id = entry->id;
        result.kind = entry->kind;
        result.source = SPOT_SOURCE_CACHE;
        result.match = SPOT_MATCH_EXACT;
        result.score = spot_scorer_score(&input, now_unix);
        result.title = spot_str_from_cstr(entry->title);
        result.subtitle = spot_str_from_cstr(entry->subtitle);
        result.target = spot_str_from_cstr(entry->target);

        if (spot_result_list_push(out, &result) != SPOT_OK) {
            spot_result_list_clear(out);
            return SPOT_ERR_OUT_OF_MEMORY;
        }
    }

    spot_result_list_sort_by_score(out);
    spot_result_list_truncate(out, limit);
    return SPOT_OK;
}

size_t spot_query_cache_prune(spot_query_cache* cache, uint64_t now_unix, uint64_t max_age_seconds) {
    size_t removed = 0;
    size_t i;

    if (cache == NULL) {
        return 0;
    }

    for (i = 0; i < cache->bucket_count; ++i) {
        cache_record* record = cache->buckets[i];
        while (record != NULL) {
            cache_record* next = record->next;
            if (now_unix > record->last_access && now_unix - record->last_access > max_age_seconds) {
                unlink_record(cache, record);
                ++removed;
            }
            record = next;
        }
    }
    return removed;
}

size_t spot_query_cache_size(const spot_query_cache* cache) {
    return cache == NULL ? 0 : cache->record_count;
}

/* ---------- SQLite 持久化 ---------- */

enum { SPOT_CACHE_DB_BUSY_TIMEOUT_MS = 3000, SPOT_CACHE_DB_SCHEMA_VERSION = 1 };

static const char* const kCacheResetSql[] = {
    "DROP TABLE IF EXISTS entries",
    "DROP TABLE IF EXISTS queries",
    "CREATE TABLE queries (key TEXT PRIMARY KEY, last_access INTEGER NOT NULL)",
    "CREATE TABLE entries ("
    "  query_key TEXT NOT NULL,"
    "  id INTEGER NOT NULL,"
    "  kind INTEGER NOT NULL,"
    "  title TEXT NOT NULL,"
    "  subtitle TEXT NOT NULL,"
    "  target TEXT NOT NULL,"
    "  use_count INTEGER NOT NULL,"
    "  last_used INTEGER NOT NULL,"
    "  PRIMARY KEY (query_key, id)"
    ")",
    "PRAGMA user_version = 1",
};

static const char* const kSaveQuerySql = "INSERT INTO queries (key, last_access) VALUES (?1, ?2)";
static const char* const kSaveEntrySql =
    "INSERT INTO entries (query_key, id, kind, title, subtitle, target, use_count, last_used)"
    " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)";
static const char* const kLoadEntriesSql =
    "SELECT q.key, q.last_access, e.id, e.kind, e.title, e.subtitle, e.target, e.use_count, e.last_used"
    " FROM queries q JOIN entries e ON e.query_key = q.key"
    " ORDER BY q.last_access DESC, q.key ASC, e.id ASC";

static spot_status cache_status_from_sqlite(int rc) {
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

/* 读取/校验快照时，除内存不足外的一切失败都视为内容非法（PARSE）。 */
static spot_status cache_load_status(int rc) {
    if (rc == SQLITE_OK || rc == SQLITE_ROW || rc == SQLITE_DONE) {
        return SPOT_OK;
    }
    return rc == SQLITE_NOMEM ? SPOT_ERR_OUT_OF_MEMORY : SPOT_ERR_PARSE;
}

static spot_status cache_exec_one(sqlite3* db, const char* sql) {
    char* message = NULL;
    const int rc = sqlite3_exec(db, sql, NULL, NULL, &message);
    if (rc != SQLITE_OK) {
        SPOT_LOG_WARN("查询缓存 SQLite 执行失败（%d）：%s；SQL=%s", rc, message != NULL ? message : sqlite3_errmsg(db),
                      sql);
    }
    sqlite3_free(message);
    return cache_status_from_sqlite(rc);
}

static void cache_bind_text(sqlite3_stmt* stmt, int position, spot_str value) {
    const char* data = value.data != NULL ? value.data : "";
    const size_t len = value.data != NULL ? value.len : 0;
    const int bytes = len > (size_t)INT_MAX ? INT_MAX : (int)len;

    sqlite3_bind_text(stmt, position, data, bytes, SQLITE_TRANSIENT);
}

static sqlite3_int64 cache_time_to_sqlite(uint64_t value) {
    return (sqlite3_int64)(value > (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : value);
}

static uint64_t cache_clamp_time(sqlite3_int64 value, uint64_t now_unix) {
    if (value <= 0) {
        return 0;
    }
    const uint64_t time = (uint64_t)value;
    return time > now_unix ? now_unix : time;
}

static spot_status cache_write_records(sqlite3* db, const spot_query_cache* cache) {
    sqlite3_stmt* query_stmt = NULL;
    sqlite3_stmt* entry_stmt = NULL;
    spot_status status = cache_status_from_sqlite(sqlite3_prepare_v2(db, kSaveQuerySql, -1, &query_stmt, NULL));

    if (spot_status_ok(status)) {
        status = cache_status_from_sqlite(sqlite3_prepare_v2(db, kSaveEntrySql, -1, &entry_stmt, NULL));
    }
    for (size_t b = 0; spot_status_ok(status) && b < cache->bucket_count; ++b) {
        for (cache_record* record = cache->buckets[b]; spot_status_ok(status) && record != NULL;
             record = record->next) {
            cache_bind_text(query_stmt, 1, spot_str_from(record->key, record->key_len));
            sqlite3_bind_int64(query_stmt, 2, cache_time_to_sqlite(record->last_access));
            status = cache_status_from_sqlite(sqlite3_step(query_stmt));
            sqlite3_reset(query_stmt);
            sqlite3_clear_bindings(query_stmt);
            for (size_t i = 0; spot_status_ok(status) && i < record->count; ++i) {
                const cache_entry* entry = &record->entries[i];
                cache_bind_text(entry_stmt, 1, spot_str_from(record->key, record->key_len));
                sqlite3_bind_int64(entry_stmt, 2, (sqlite3_int64)entry->id);
                sqlite3_bind_int(entry_stmt, 3, (int)entry->kind);
                cache_bind_text(entry_stmt, 4, spot_str_from_cstr(entry->title));
                cache_bind_text(entry_stmt, 5, spot_str_from_cstr(entry->subtitle));
                cache_bind_text(entry_stmt, 6, spot_str_from_cstr(entry->target));
                sqlite3_bind_int64(entry_stmt, 7, (sqlite3_int64)entry->use_count);
                sqlite3_bind_int64(entry_stmt, 8, cache_time_to_sqlite(entry->last_used_unix));
                status = cache_status_from_sqlite(sqlite3_step(entry_stmt));
                sqlite3_reset(entry_stmt);
                sqlite3_clear_bindings(entry_stmt);
            }
        }
    }
    sqlite3_finalize(entry_stmt);
    sqlite3_finalize(query_stmt);
    return status;
}

spot_status spot_query_cache_save(const spot_query_cache* cache, const char* utf8_path) {
    sqlite3* db = NULL;
    spot_status status;
    int begun = 0;

    if (cache == NULL || utf8_path == NULL || utf8_path[0] == '\0') {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (sqlite3_open_v2(utf8_path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, NULL) !=
        SQLITE_OK) {
        SPOT_LOG_WARN("打开查询缓存快照失败：%s", db != NULL ? sqlite3_errmsg(db) : "unknown");
        sqlite3_close(db);
        return SPOT_ERR_IO;
    }
    (void)sqlite3_busy_timeout(db, SPOT_CACHE_DB_BUSY_TIMEOUT_MS);
    /* 快照文件需独立可读：不启用 WAL，避免提交后依赖 -wal 边车文件。 */
    (void)cache_exec_one(db, "PRAGMA journal_mode = DELETE");

    status = cache_exec_one(db, "BEGIN IMMEDIATE");
    if (spot_status_ok(status)) {
        begun = 1;
        for (size_t i = 0; spot_status_ok(status) && i < sizeof(kCacheResetSql) / sizeof(kCacheResetSql[0]); ++i) {
            status = cache_exec_one(db, kCacheResetSql[i]);
        }
    }
    if (spot_status_ok(status)) {
        status = cache_write_records(db, cache);
    }
    if (begun) {
        if (spot_status_ok(status)) {
            status = cache_exec_one(db, "COMMIT");
        }
        if (!spot_status_ok(status)) {
            (void)cache_exec_one(db, "ROLLBACK");
        }
    }
    sqlite3_close(db);
    return status;
}

static spot_status cache_read_user_version(sqlite3* db, int* out_version) {
    sqlite3_stmt* stmt = NULL;
    spot_status status;
    int rc;

    *out_version = 0;
    rc = sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, NULL);
    status = cache_load_status(rc);
    if (spot_status_ok(status)) {
        rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            *out_version = sqlite3_column_int(stmt, 0);
        } else {
            status = cache_load_status(rc);
        }
    }
    sqlite3_finalize(stmt);
    return status;
}

static spot_status cache_check_orphans(sqlite3* db) {
    sqlite3_stmt* stmt = NULL;
    spot_status status = cache_load_status(sqlite3_prepare_v2(
        db, "SELECT EXISTS(SELECT 1 FROM entries e LEFT JOIN queries q ON q.key = e.query_key WHERE q.key IS NULL)", -1,
        &stmt, NULL));

    if (spot_status_ok(status)) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            if (sqlite3_column_int(stmt, 0) != 0) {
                status = SPOT_ERR_PARSE;
            }
        } else {
            status = cache_load_status(rc);
        }
    }
    sqlite3_finalize(stmt);
    return status;
}

static spot_str cache_column_text(sqlite3_stmt* stmt, int column) {
    const unsigned char* text = sqlite3_column_text(stmt, column);
    const int bytes = sqlite3_column_bytes(stmt, column);

    if (text == NULL || bytes <= 0) {
        return spot_str_empty();
    }
    return spot_str_from((const char*)text, (size_t)bytes);
}

/* 列顺序：0 key、1 last_access、2 id、3 kind、4 title、5 subtitle、6 target、7 use_count、8 last_used。 */
static int cache_row_is_valid(sqlite3_stmt* stmt) {
    sqlite3_int64 kind;
    sqlite3_int64 use_count;

    if (sqlite3_column_type(stmt, 0) != SQLITE_TEXT || sqlite3_column_bytes(stmt, 0) <= 0) {
        return 0;
    }
    if (sqlite3_column_type(stmt, 1) != SQLITE_INTEGER || sqlite3_column_type(stmt, 2) != SQLITE_INTEGER ||
        sqlite3_column_type(stmt, 3) != SQLITE_INTEGER) {
        return 0;
    }
    if (sqlite3_column_type(stmt, 4) != SQLITE_TEXT || sqlite3_column_type(stmt, 5) != SQLITE_TEXT ||
        sqlite3_column_type(stmt, 6) != SQLITE_TEXT) {
        return 0;
    }
    if (sqlite3_column_type(stmt, 7) != SQLITE_INTEGER || sqlite3_column_type(stmt, 8) != SQLITE_INTEGER) {
        return 0;
    }
    /* id 是任意 64 位值（最高位可能为 1，按 SQLite 有符号整数存为负数），只拒绝 0。 */
    if (sqlite3_column_int64(stmt, 2) == 0) {
        return 0;
    }
    kind = sqlite3_column_int64(stmt, 3);
    if (kind < (sqlite3_int64)SPOT_ITEM_UNKNOWN || kind > (sqlite3_int64)SPOT_ITEM_AI) {
        return 0;
    }
    use_count = sqlite3_column_int64(stmt, 7);
    if (use_count < 0 || use_count > (sqlite3_int64)UINT32_MAX) {
        return 0;
    }
    return 1;
}

static spot_status cache_load_rows(sqlite3* db, spot_query_cache* cache, uint64_t now_unix) {
    sqlite3_stmt* stmt = NULL;
    spot_status status = cache_load_status(sqlite3_prepare_v2(db, kLoadEntriesSql, -1, &stmt, NULL));

    if (spot_status_ok(status)) {
        for (;;) {
            const int rc = sqlite3_step(stmt);
            spot_cache_hit hit = {0};
            spot_str key;
            uint64_t last_access;
            spot_status recorded;

            if (rc == SQLITE_DONE) {
                break;
            }
            if (rc != SQLITE_ROW) {
                status = cache_load_status(rc);
                break;
            }
            if (!cache_row_is_valid(stmt)) {
                status = SPOT_ERR_PARSE;
                break;
            }
            key = cache_column_text(stmt, 0);
            last_access = cache_clamp_time(sqlite3_column_int64(stmt, 1), now_unix);
            hit.id = (uint64_t)sqlite3_column_int64(stmt, 2);
            hit.kind = (spot_item_kind)sqlite3_column_int(stmt, 3);
            hit.title = cache_column_text(stmt, 4);
            hit.subtitle = cache_column_text(stmt, 5);
            hit.target = cache_column_text(stmt, 6);
            hit.use_count = (uint32_t)sqlite3_column_int64(stmt, 7);
            hit.last_used_unix = cache_clamp_time(sqlite3_column_int64(stmt, 8), now_unix);
            recorded = spot_query_cache_record(cache, key, &hit, last_access);
            if (!spot_status_ok(recorded)) {
                status = recorded == SPOT_ERR_INVALID_ARGUMENT ? SPOT_ERR_PARSE : recorded;
                break;
            }
        }
    }
    sqlite3_finalize(stmt);
    return status;
}

spot_status spot_query_cache_load(spot_query_cache* cache, const char* utf8_path, uint64_t now_unix) {
    sqlite3* db = NULL;
    spot_query_cache* temp = NULL;
    spot_status status;
    int version = 0;

    if (cache == NULL || utf8_path == NULL || utf8_path[0] == '\0') {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (sqlite3_open_v2(utf8_path, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, NULL) != SQLITE_OK) {
        SPOT_LOG_WARN("打开查询缓存快照失败：%s", db != NULL ? sqlite3_errmsg(db) : "unknown");
        sqlite3_close(db);
        return SPOT_ERR_NOT_FOUND;
    }
    (void)sqlite3_busy_timeout(db, SPOT_CACHE_DB_BUSY_TIMEOUT_MS);

    status = cache_read_user_version(db, &version);
    if (spot_status_ok(status) && version != SPOT_CACHE_DB_SCHEMA_VERSION) {
        SPOT_LOG_WARN("查询缓存快照 schema 版本 %d 与当前 %d 不一致，拒绝导入", version, SPOT_CACHE_DB_SCHEMA_VERSION);
        status = SPOT_ERR_PARSE;
    }
    if (spot_status_ok(status)) {
        status = cache_check_orphans(db);
    }
    if (spot_status_ok(status)) {
        temp = spot_query_cache_create(cache->max_records);
        if (temp == NULL) {
            status = SPOT_ERR_OUT_OF_MEMORY;
        }
    }
    if (spot_status_ok(status)) {
        status = cache_load_rows(db, temp, now_unix);
    }
    sqlite3_close(db);

    if (spot_status_ok(status)) {
        /*
         * 临时缓存按目标上限创建，桶数与 max_records 相同；只交换内容数组，
         * 失败路径完全不触碰目标缓存。
         */
        cache_record** old_buckets = cache->buckets;
        const size_t old_count = cache->record_count;
        cache->buckets = temp->buckets;
        cache->record_count = temp->record_count;
        temp->buckets = old_buckets;
        temp->record_count = old_count;
    }
    spot_query_cache_destroy(temp);
    return status;
}
