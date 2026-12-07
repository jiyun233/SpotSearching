#include "spot/cache/query_cache.h"

#include <stdlib.h>
#include <string.h>

#include "spot/search/scorer.h"

typedef struct cache_entry {
    uint64_t id;
    spot_item_kind kind;
    char *title;
    char *subtitle;
    char *target;
    uint32_t use_count;
    uint64_t last_used_unix;
} cache_entry;

typedef struct cache_record {
    struct cache_record *next;
    char *key;
    size_t key_len;
    cache_entry *entries;
    size_t count;
    size_t capacity;
    uint64_t last_access;
} cache_record;

struct spot_query_cache {
    cache_record **buckets;
    size_t bucket_count;
    size_t record_count;
    size_t max_records;
};

static size_t next_power_of_two(size_t value)
{
    size_t result = 16;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

static void entry_release(cache_entry *entry)
{
    free(entry->title);
    free(entry->subtitle);
    free(entry->target);
    entry->title = NULL;
    entry->subtitle = NULL;
    entry->target = NULL;
}

static void record_free(cache_record *record)
{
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

spot_query_cache *spot_query_cache_create(size_t max_queries)
{
    spot_query_cache *cache;

    if (max_queries == 0) {
        max_queries = 256;
    }
    cache = (spot_query_cache *)calloc(1, sizeof(spot_query_cache));
    if (cache == NULL) {
        return NULL;
    }
    cache->max_records = max_queries;
    cache->bucket_count = next_power_of_two(max_queries * 2);
    cache->buckets = (cache_record **)calloc(cache->bucket_count, sizeof(cache_record *));
    if (cache->buckets == NULL) {
        free(cache);
        return NULL;
    }
    return cache;
}

void spot_query_cache_clear(spot_query_cache *cache)
{
    size_t i;

    if (cache == NULL) {
        return;
    }
    for (i = 0; i < cache->bucket_count; ++i) {
        cache_record *record = cache->buckets[i];
        while (record != NULL) {
            cache_record *next = record->next;
            record_free(record);
            record = next;
        }
        cache->buckets[i] = NULL;
    }
    cache->record_count = 0;
}

void spot_query_cache_destroy(spot_query_cache *cache)
{
    if (cache == NULL) {
        return;
    }
    spot_query_cache_clear(cache);
    free(cache->buckets);
    free(cache);
}

static cache_record *find_record(cache_record *head, spot_str query)
{
    spot_str key = spot_str_from(query.data, query.len);

    while (head != NULL) {
        if (head->key_len == query.len &&
            spot_str_eq_ascii_ci(spot_str_from(head->key, head->key_len), key)) {
            return head;
        }
        head = head->next;
    }
    return NULL;
}

static cache_record *find_or_create_record(spot_query_cache *cache, spot_str query, uint64_t now_unix)
{
    size_t bucket = spot_str_hash_ascii_ci(query) & (cache->bucket_count - 1);
    cache_record *record = find_record(cache->buckets[bucket], query);

    if (record != NULL) {
        return record;
    }

    record = (cache_record *)calloc(1, sizeof(cache_record));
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

static void unlink_record(spot_query_cache *cache, cache_record *target)
{
    size_t bucket = spot_str_hash_ascii_ci(spot_str_from(target->key, target->key_len)) &
                    (cache->bucket_count - 1);
    cache_record **cursor = &cache->buckets[bucket];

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

static void evict_lru(spot_query_cache *cache)
{
    cache_record *oldest = NULL;
    size_t i;

    for (i = 0; i < cache->bucket_count; ++i) {
        cache_record *record = cache->buckets[i];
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

spot_status spot_query_cache_record(spot_query_cache *cache,
                                    spot_str query,
                                    const spot_cache_hit *hit,
                                    uint64_t now_unix)
{
    cache_record *record;
    cache_entry *entry = NULL;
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
            cache_entry *grown = (cache_entry *)realloc(record->entries, next_capacity * sizeof(cache_entry));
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

spot_status spot_query_cache_lookup(spot_query_cache *cache,
                                    spot_str query,
                                    size_t limit,
                                    uint64_t now_unix,
                                    spot_result_list *out)
{
    cache_record *record;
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
        const cache_entry *entry = &record->entries[i];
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

size_t spot_query_cache_prune(spot_query_cache *cache,
                              uint64_t now_unix,
                              uint64_t max_age_seconds)
{
    size_t removed = 0;
    size_t i;

    if (cache == NULL) {
        return 0;
    }

    for (i = 0; i < cache->bucket_count; ++i) {
        cache_record *record = cache->buckets[i];
        while (record != NULL) {
            cache_record *next = record->next;
            if (now_unix > record->last_access && now_unix - record->last_access > max_age_seconds) {
                unlink_record(cache, record);
                ++removed;
            }
            record = next;
        }
    }
    return removed;
}

size_t spot_query_cache_size(const spot_query_cache *cache)
{
    return cache == NULL ? 0 : cache->record_count;
}
