#include "spot/search/engine.h"

#include <stdlib.h>

#include "spot/search/scorer.h"

struct spot_fast_engine {
    spot_item *items;
    size_t count;
    size_t capacity;
};

spot_fast_engine *spot_fast_engine_create(void)
{
    spot_fast_engine *engine = (spot_fast_engine *)calloc(1, sizeof(spot_fast_engine));
    return engine;
}

void spot_fast_engine_destroy(spot_fast_engine *engine)
{
    if (engine == NULL) {
        return;
    }
    free(engine->items);
    free(engine);
}

static int find_index_by_id(const spot_fast_engine *engine, uint64_t id)
{
    size_t i;

    for (i = 0; i < engine->count; ++i) {
        if (engine->items[i].id == id) {
            return (int)i;
        }
    }
    return -1;
}

spot_status spot_fast_engine_add(spot_fast_engine *engine, const spot_item *item)
{
    if (engine == NULL || item == NULL || item->id == 0) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (find_index_by_id(engine, item->id) >= 0) {
        return SPOT_ERR_ALREADY_EXISTS;
    }

    if (engine->count == engine->capacity) {
        size_t next_capacity = engine->capacity == 0 ? 64 : engine->capacity * 2;
        spot_item *grown = (spot_item *)realloc(engine->items, next_capacity * sizeof(spot_item));
        if (grown == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        engine->items = grown;
        engine->capacity = next_capacity;
    }

    engine->items[engine->count] = *item;
    ++engine->count;
    return SPOT_OK;
}

spot_status spot_fast_engine_remove(spot_fast_engine *engine, uint64_t id)
{
    int index;

    if (engine == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    index = find_index_by_id(engine, id);
    if (index < 0) {
        return SPOT_ERR_NOT_FOUND;
    }

    /* 顺序无关，用尾元素填补以保持 O(1)。 */
    engine->items[(size_t)index] = engine->items[engine->count - 1];
    --engine->count;
    return SPOT_OK;
}

size_t spot_fast_engine_size(const spot_fast_engine *engine)
{
    return engine == NULL ? 0 : engine->count;
}

typedef struct field_probe {
    spot_str text;
    uint32_t weight_percent;
} field_probe;

/*
 * 同一查询在多个字段上命中时取加权最高者：
 * 标题 100%，别名 95%，副标题 90%，目标路径 85%。
 */
static uint16_t best_field_quality(const spot_item *item, spot_str query, spot_match_kind *out_kind)
{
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

spot_status spot_fast_engine_search(const spot_fast_engine *engine,
                                    spot_str query,
                                    uint64_t now_unix,
                                    size_t limit,
                                    const spot_cancel_source *cancel,
                                    spot_result_list *out)
{
    size_t i;

    if (engine == NULL || out == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (limit == 0 || spot_str_is_empty(query)) {
        return SPOT_OK;
    }

    for (i = 0; i < engine->count; ++i) {
        const spot_item *item = &engine->items[i];
        spot_match_kind kind = SPOT_MATCH_NONE;
        uint16_t quality;
        spot_score_input score_input;
        spot_result result;

        if (cancel != NULL && spot_cancel_source_is_cancelled(cancel)) {
            spot_result_list_clear(out);
            return SPOT_ERR_CANCELLED;
        }

        quality = best_field_quality(item, query, &kind);
        if (quality == 0) {
            continue;
        }

        score_input.match_quality = quality;
        score_input.use_count = item->use_count;
        score_input.last_used_unix = item->last_used_unix;
        score_input.source = SPOT_SOURCE_FAST;
        score_input.pinned = item->pinned;

        result.id = item->id;
        result.kind = item->kind;
        result.source = SPOT_SOURCE_FAST;
        result.match = kind;
        result.score = spot_scorer_score(&score_input, now_unix);
        result.title = item->title;
        result.subtitle = item->subtitle;
        result.target = item->target;

        if (spot_result_list_push(out, &result) != SPOT_OK) {
            spot_result_list_clear(out);
            return SPOT_ERR_OUT_OF_MEMORY;
        }
    }

    spot_result_list_sort_by_score(out);
    spot_result_list_dedup_by_id(out);
    spot_result_list_truncate(out, limit);
    return SPOT_OK;
}
