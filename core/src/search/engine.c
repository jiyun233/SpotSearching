#include "spot/search/engine.h"

#include <stdlib.h>
#include <string.h>

#include "spot/common/pinyin.h"
#include "spot/common/utf8.h"
#include "spot/search/scorer.h"

/*
 * L1 内存引擎：
 *   - 条目存于动态数组，删除用尾元素填补；
 *   - id -> slot 哈希表把新增去重与删除查找降为均摊 O(1)；
 *   - 条目数达到 SPOT_FAST_ENGINE_INDEX_THRESHOLD 后维护码点倒排索引：
 *     键包含字段中折叠后的非分隔符码点与汉字主/次读音的 ASCII 字母（拼音），
 *     查询用最小倒排表取候选、Bloom 位图快速拒绝，再交给匹配器确认规则与质量；
 *   - 索引在 add 时增量追加；remove 后若仍达阈值则重建（保证 slot 稳定）。
 */

#define SPOT_SLOT_EMPTY ((size_t) - 1)
#define SPOT_SLOT_TOMBSTONE ((size_t) - 2)

typedef struct engine_slot_entry {
    uint64_t id;
    size_t slot;
} engine_slot_entry;

typedef struct posting {
    uint32_t key;
    uint64_t* ids;
    size_t count;
    size_t capacity;
    int occupied;
} posting;

typedef struct engine_index {
    posting* postings;
    size_t posting_capacity;
    size_t posting_count;
    uint64_t* masks;
    size_t mask_capacity;
} engine_index;

struct spot_fast_engine {
    spot_item* items;
    size_t count;
    size_t capacity;

    engine_slot_entry* slots;
    size_t slot_capacity;
    size_t slot_tombstones;

    engine_index* index;
};

static size_t hash_id(uint64_t id) {
    id ^= id >> 33u;
    id *= UINT64_C(0xff51afd7ed558ccd);
    id ^= id >> 33u;
    id *= UINT64_C(0xc4ceb9fe1a85ec53);
    id ^= id >> 33u;
    return (size_t)id;
}

static size_t hash_key(uint32_t key) {
    return (size_t)(key * 2654435761u);
}

static uint64_t character_mask(uint32_t cp) {
    return UINT64_C(1) << ((cp * 2654435761u) >> 26u);
}

/* ------------------------------------------------------------------ id -> slot 哈希表 */

static int map_rehash(spot_fast_engine* engine, size_t capacity) {
    engine_slot_entry* grown = (engine_slot_entry*)malloc(capacity * sizeof(engine_slot_entry));
    size_t i;

    if (grown == NULL) {
        return 0;
    }
    for (i = 0; i < capacity; ++i) {
        grown[i].id = 0;
        grown[i].slot = SPOT_SLOT_EMPTY;
    }
    if (engine->slots != NULL) {
        for (i = 0; i < engine->slot_capacity; ++i) {
            const engine_slot_entry entry = engine->slots[i];
            if (entry.slot < SPOT_SLOT_TOMBSTONE) {
                size_t probe = hash_id(entry.id) & (capacity - 1);
                while (grown[probe].slot != SPOT_SLOT_EMPTY) {
                    probe = (probe + 1) & (capacity - 1);
                }
                grown[probe] = entry;
            }
        }
        free(engine->slots);
    }
    engine->slots = grown;
    engine->slot_capacity = capacity;
    engine->slot_tombstones = 0;
    return 1;
}

static int map_ensure_insert(spot_fast_engine* engine, size_t live_after) {
    size_t next;

    if (engine->slot_capacity != 0 && (live_after + engine->slot_tombstones) * 10u < engine->slot_capacity * 7u) {
        return 1;
    }
    next = engine->slot_capacity == 0 ? 64u : engine->slot_capacity;
    while (next < 64u || (live_after + 1u) * 10u >= next * 7u) {
        next *= 2u;
    }
    return map_rehash(engine, next);
}

static engine_slot_entry* map_find_mut(spot_fast_engine* engine, uint64_t id) {
    size_t probe;

    if (engine->slot_capacity == 0) {
        return NULL;
    }
    probe = hash_id(id) & (engine->slot_capacity - 1);
    for (;;) {
        engine_slot_entry* entry = &engine->slots[probe];
        if (entry->slot == SPOT_SLOT_EMPTY) {
            return NULL;
        }
        if (entry->slot < SPOT_SLOT_TOMBSTONE && entry->id == id) {
            return entry;
        }
        probe = (probe + 1) & (engine->slot_capacity - 1);
    }
}

static const engine_slot_entry* map_find_const(const spot_fast_engine* engine, uint64_t id) {
    size_t probe;

    if (engine->slot_capacity == 0) {
        return NULL;
    }
    probe = hash_id(id) & (engine->slot_capacity - 1);
    for (;;) {
        const engine_slot_entry* entry = &engine->slots[probe];
        if (entry->slot == SPOT_SLOT_EMPTY) {
            return NULL;
        }
        if (entry->slot < SPOT_SLOT_TOMBSTONE && entry->id == id) {
            return entry;
        }
        probe = (probe + 1) & (engine->slot_capacity - 1);
    }
}

static void map_insert_raw(spot_fast_engine* engine, uint64_t id, size_t slot) {
    size_t probe = hash_id(id) & (engine->slot_capacity - 1);
    size_t first_tombstone = SPOT_SLOT_EMPTY;

    for (;;) {
        engine_slot_entry* entry = &engine->slots[probe];
        if (entry->slot == SPOT_SLOT_EMPTY) {
            if (first_tombstone != SPOT_SLOT_EMPTY) {
                entry = &engine->slots[first_tombstone];
                --engine->slot_tombstones;
            }
            entry->id = id;
            entry->slot = slot;
            return;
        }
        if (entry->slot == SPOT_SLOT_TOMBSTONE && first_tombstone == SPOT_SLOT_EMPTY) {
            first_tombstone = probe;
        }
        probe = (probe + 1) & (engine->slot_capacity - 1);
    }
}

static void map_erase_mut(spot_fast_engine* engine, uint64_t id) {
    engine_slot_entry* entry = map_find_mut(engine, id);
    if (entry != NULL) {
        entry->slot = SPOT_SLOT_TOMBSTONE;
        ++engine->slot_tombstones;
    }
}

/* ------------------------------------------------------------------ 倒排索引 */

static void index_clear(engine_index* index) {
    size_t i;

    if (index == NULL) {
        return;
    }
    for (i = 0; i < index->posting_capacity; ++i) {
        if (index->postings[i].occupied) {
            free(index->postings[i].ids);
        }
    }
    free(index->postings);
    free(index->masks);
    free(index);
}

static posting* index_find_posting(const engine_index* index, uint32_t key) {
    size_t probe;

    if (index->posting_capacity == 0) {
        return NULL;
    }
    probe = hash_key(key) & (index->posting_capacity - 1);
    for (;;) {
        posting* list = &index->postings[probe];
        if (!list->occupied) {
            return NULL;
        }
        if (list->key == key) {
            return list;
        }
        probe = (probe + 1) & (index->posting_capacity - 1);
    }
}

static int index_grow(engine_index* index) {
    const size_t next = index->posting_capacity == 0 ? 256u : index->posting_capacity * 2u;
    posting* grown = (posting*)calloc(next, sizeof(posting));
    size_t i;

    if (grown == NULL) {
        return 0;
    }
    if (index->postings != NULL) {
        for (i = 0; i < index->posting_capacity; ++i) {
            const posting* old = &index->postings[i];
            if (old->occupied) {
                size_t probe = hash_key(old->key) & (next - 1);
                while (grown[probe].occupied) {
                    probe = (probe + 1) & (next - 1);
                }
                grown[probe] = *old;
            }
        }
        free(index->postings);
    }
    index->postings = grown;
    index->posting_capacity = next;
    return 1;
}

static posting* index_ensure_posting(engine_index* index, uint32_t key) {
    posting* list;
    size_t probe;

    if ((index->posting_count + 1u) * 2u >= index->posting_capacity) {
        if (!index_grow(index)) {
            return NULL;
        }
    }
    probe = hash_key(key) & (index->posting_capacity - 1);
    for (;;) {
        list = &index->postings[probe];
        if (!list->occupied) {
            list->occupied = 1;
            list->key = key;
            ++index->posting_count;
            return list;
        }
        if (list->key == key) {
            return list;
        }
        probe = (probe + 1) & (index->posting_capacity - 1);
    }
}

static int index_add_key(engine_index* index, uint32_t key, uint64_t id, size_t slot) {
    posting* list = index_ensure_posting(index, key);

    if (list == NULL) {
        return 0;
    }
    index->masks[slot] |= character_mask(key);
    /* 同一个条目连续写入所有键：重复键总是紧邻倒排表尾部。 */
    if (list->count != 0 && list->ids[list->count - 1] == id) {
        return 1;
    }
    if (list->count == list->capacity) {
        const size_t next = list->capacity == 0 ? 16u : list->capacity * 2u;
        uint64_t* grown = (uint64_t*)realloc(list->ids, next * sizeof(uint64_t));
        if (grown == NULL) {
            return 0;
        }
        list->ids = grown;
        list->capacity = next;
    }
    list->ids[list->count++] = id;
    return 1;
}

static int index_add_text(engine_index* index, spot_str text, uint64_t id, size_t slot) {
    size_t offset = 0;

    while (offset < text.len) {
        const spot_rune rune = spot_utf8_decode(text.data + offset, text.len - offset);
        const char* readings[2] = {NULL, NULL};
        size_t reading_count;
        size_t r;
        offset += rune.size;
        if (spot_utf8_is_separator(rune.cp)) {
            continue;
        }
        if (!index_add_key(index, spot_utf8_fold_case(rune.cp), id, slot)) {
            return 0;
        }
        reading_count = spot_pinyin_readings(rune.cp, readings);
        for (r = 0; r < reading_count; ++r) {
            const char* syllable = readings[r];
            for (; *syllable != '\0'; ++syllable) {
                if (!index_add_key(index, (uint32_t)(unsigned char)*syllable, id, slot)) {
                    return 0;
                }
            }
        }
    }
    return 1;
}

static int index_add_item(engine_index* index, const spot_item* item, uint64_t id, size_t slot) {
    return index_add_text(index, item->title, id, slot) && index_add_text(index, item->keywords, id, slot) &&
           index_add_text(index, item->subtitle, id, slot) && index_add_text(index, item->target, id, slot);
}

static engine_index* build_index(const spot_fast_engine* engine) {
    engine_index* index = (engine_index*)calloc(1, sizeof(engine_index));
    size_t i;

    if (index == NULL) {
        return NULL;
    }
    index->masks = (uint64_t*)calloc(engine->count == 0 ? 1 : engine->count, sizeof(uint64_t));
    if (index->masks == NULL) {
        free(index);
        return NULL;
    }
    index->mask_capacity = engine->count == 0 ? 1 : engine->count;
    for (i = 0; i < engine->count; ++i) {
        if (!index_add_item(index, &engine->items[i], engine->items[i].id, i)) {
            index_clear(index);
            return NULL;
        }
    }
    return index;
}

static int index_ensure_masks(engine_index* index, size_t count) {
    size_t next;
    uint64_t* grown;

    if (count <= index->mask_capacity) {
        return 1;
    }
    next = index->mask_capacity == 0 ? 16u : index->mask_capacity;
    while (next < count) {
        next *= 2u;
    }
    grown = (uint64_t*)realloc(index->masks, next * sizeof(uint64_t));
    if (grown == NULL) {
        return 0;
    }
    memset(grown + index->mask_capacity, 0, (next - index->mask_capacity) * sizeof(uint64_t));
    index->masks = grown;
    index->mask_capacity = next;
    return 1;
}

/* ------------------------------------------------------------------ 搜索评估 */

typedef struct field_probe {
    spot_str text;
    uint32_t weight_percent;
} field_probe;

/*
 * 同一查询在多个字段上命中时取加权最高者：
 * 标题 100%，别名 95%，副标题 90%，目标路径 85%。
 */
static uint16_t best_field_quality(const spot_item* item, spot_str query, spot_match_kind* out_kind) {
    field_probe probes[4];
    size_t probe_count = 0;
    size_t i;
    uint16_t best = 0;

    probes[probe_count].text = item->title;
    probes[probe_count].weight_percent = 100;
    ++probe_count;

    if (!spot_str_is_empty(item->keywords)) {
        probes[probe_count].text = item->keywords;
        probes[probe_count].weight_percent = 95;
        ++probe_count;
    }
    if (!spot_str_is_empty(item->subtitle)) {
        probes[probe_count].text = item->subtitle;
        probes[probe_count].weight_percent = 90;
        ++probe_count;
    }
    if (!spot_str_is_empty(item->target)) {
        probes[probe_count].text = item->target;
        probes[probe_count].weight_percent = 85;
        ++probe_count;
    }

    for (i = 0; i < probe_count; ++i) {
        spot_match match;
        uint32_t weighted;

        if (spot_matcher_match(query, probes[i].text, &match) != SPOT_OK) {
            continue;
        }
        if (match.kind == SPOT_MATCH_NONE) {
            continue;
        }
        weighted = (uint32_t)match.quality * probes[i].weight_percent / 100u;
        if (weighted > (uint32_t)best) {
            best = (uint16_t)weighted;
            *out_kind = match.kind;
        }
    }
    return best;
}

static int evaluate_item(const spot_item* item, spot_str query, uint64_t now_unix, spot_result* result) {
    spot_match_kind kind = SPOT_MATCH_NONE;
    spot_score_input score_input;
    const uint16_t quality = best_field_quality(item, query, &kind);

    if (quality == 0) {
        return 0;
    }
    score_input.match_quality = quality;
    score_input.use_count = item->use_count;
    score_input.last_used_unix = item->last_used_unix;
    score_input.source = SPOT_SOURCE_FAST;
    score_input.pinned = item->pinned;

    result->id = item->id;
    result->kind = item->kind;
    result->source = SPOT_SOURCE_FAST;
    result->match = kind;
    result->score = spot_scorer_score(&score_input, now_unix);
    result->title = item->title;
    result->subtitle = item->subtitle;
    result->target = item->target;
    return 1;
}

static spot_status finish_results(spot_result_list* out, size_t limit) {
    spot_result_list_sort_by_score(out);
    spot_result_list_dedup_by_id(out);
    spot_result_list_truncate(out, limit);
    return SPOT_OK;
}

/* ------------------------------------------------------------------ 引擎接口 */

spot_fast_engine* spot_fast_engine_create(void) {
    return (spot_fast_engine*)calloc(1, sizeof(spot_fast_engine));
}

void spot_fast_engine_destroy(spot_fast_engine* engine) {
    if (engine == NULL) {
        return;
    }
    index_clear(engine->index);
    free(engine->slots);
    free(engine->items);
    free(engine);
}

int spot_fast_engine_index_active(const spot_fast_engine* engine) {
    return engine != NULL && engine->index != NULL;
}

spot_status spot_fast_engine_add(spot_fast_engine* engine, const spot_item* item) {
    size_t slot;

    if (engine == NULL || item == NULL || item->id == 0) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (map_find_mut(engine, item->id) != NULL) {
        return SPOT_ERR_ALREADY_EXISTS;
    }
    if (!map_ensure_insert(engine, engine->count + 1u)) {
        return SPOT_ERR_OUT_OF_MEMORY;
    }
    if (engine->count == engine->capacity) {
        const size_t next_capacity = engine->capacity == 0 ? 64u : engine->capacity * 2u;
        spot_item* grown = (spot_item*)realloc(engine->items, next_capacity * sizeof(spot_item));
        if (grown == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        engine->items = grown;
        engine->capacity = next_capacity;
    }

    slot = engine->count;
    engine->items[slot] = *item;
    map_insert_raw(engine, item->id, slot);
    ++engine->count;

    if (engine->index != NULL) {
        if (!index_ensure_masks(engine->index, engine->count) ||
            !index_add_item(engine->index, &engine->items[slot], item->id, slot)) {
            index_clear(engine->index);
            engine->index = NULL;
        }
    } else if (engine->count >= SPOT_FAST_ENGINE_INDEX_THRESHOLD) {
        engine->index = build_index(engine);
    }
    return SPOT_OK;
}

spot_status spot_fast_engine_remove(spot_fast_engine* engine, uint64_t id) {
    engine_slot_entry* entry;
    size_t slot;
    size_t last;

    if (engine == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    entry = map_find_mut(engine, id);
    if (entry == NULL) {
        return SPOT_ERR_NOT_FOUND;
    }
    slot = entry->slot;
    last = engine->count - 1u;
    if (slot != last) {
        const uint64_t moved_id = engine->items[last].id;
        engine_slot_entry* moved;
        engine->items[slot] = engine->items[last];
        moved = map_find_mut(engine, moved_id);
        if (moved != NULL) {
            moved->slot = slot;
        }
    }
    map_erase_mut(engine, id);
    --engine->count;

    if (engine->index != NULL) {
        index_clear(engine->index);
        engine->index = NULL;
        if (engine->count >= SPOT_FAST_ENGINE_INDEX_THRESHOLD) {
            engine->index = build_index(engine);
        }
    }
    return SPOT_OK;
}

size_t spot_fast_engine_size(const spot_fast_engine* engine) {
    return engine == NULL ? 0 : engine->count;
}

spot_status spot_fast_engine_search(const spot_fast_engine* engine, spot_str query, uint64_t now_unix, size_t limit,
                                    const spot_cancel_source* cancel, spot_result_list* out) {
    size_t i;

    if (engine == NULL || out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (limit == 0 || spot_str_is_empty(query)) {
        return SPOT_OK;
    }

    if (engine->index != NULL) {
        const engine_index* index = engine->index;
        const posting* smallest = NULL;
        uint64_t query_mask = 0;
        size_t key_count = 0;
        size_t offset = 0;
        int fallback = 0;

        while (offset < query.len) {
            const spot_rune rune = spot_utf8_decode(query.data + offset, query.len - offset);
            const posting* list;
            const uint32_t cp = spot_utf8_fold_case(rune.cp);
            offset += rune.size;
            if (spot_utf8_is_separator(rune.cp)) {
                continue;
            }
            list = index_find_posting(index, cp);
            if (list == NULL || list->count == 0) {
                /* 所有匹配规则都要求查询码点出现（折叠后或拼音展开中）；缺键可直接返回空。 */
                return SPOT_OK;
            }
            if (smallest == NULL || list->count < smallest->count) {
                smallest = list;
            }
            query_mask |= character_mask(cp);
            if (++key_count > 128u) {
                fallback = 1;
                break;
            }
        }
        if (!fallback && smallest != NULL) {
            for (i = 0; i < smallest->count; ++i) {
                const engine_slot_entry* entry;
                const spot_item* item;
                spot_result result;

                if (cancel != NULL && spot_cancel_source_is_cancelled(cancel)) {
                    spot_result_list_clear(out);
                    return SPOT_ERR_CANCELLED;
                }
                entry = map_find_const(engine, smallest->ids[i]);
                if (entry == NULL) {
                    continue;
                }
                if ((index->masks[entry->slot] & query_mask) != query_mask) {
                    continue;
                }
                item = &engine->items[entry->slot];
                if (!evaluate_item(item, query, now_unix, &result)) {
                    continue;
                }
                if (spot_result_list_push(out, &result) != SPOT_OK) {
                    spot_result_list_clear(out);
                    return SPOT_ERR_OUT_OF_MEMORY;
                }
            }
            return finish_results(out, limit);
        }
    }

    for (i = 0; i < engine->count; ++i) {
        spot_result result;

        if (cancel != NULL && spot_cancel_source_is_cancelled(cancel)) {
            spot_result_list_clear(out);
            return SPOT_ERR_CANCELLED;
        }
        if (!evaluate_item(&engine->items[i], query, now_unix, &result)) {
            continue;
        }
        if (spot_result_list_push(out, &result) != SPOT_OK) {
            spot_result_list_clear(out);
            return SPOT_ERR_OUT_OF_MEMORY;
        }
    }
    return finish_results(out, limit);
}
