#ifndef SPOT_SEARCH_RESULT_H
#define SPOT_SEARCH_RESULT_H

#include <stddef.h>
#include <stdint.h>

#include "spot/common/status.h"
#include "spot/common/str.h"
#include "spot/search/matcher.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum spot_item_kind {
    SPOT_ITEM_UNKNOWN = 0,
    SPOT_ITEM_APP = 1,
    SPOT_ITEM_FILE = 2,
    SPOT_ITEM_FOLDER = 3,
    SPOT_ITEM_COMMAND = 4,
    SPOT_ITEM_WEB = 5,
    SPOT_ITEM_AI = 6
} spot_item_kind;

/* 结果来源，同时用于评分中的来源权重。 */
typedef enum spot_source {
    SPOT_SOURCE_CACHE = 0,
    SPOT_SOURCE_FAST = 1,
    SPOT_SOURCE_INDEX = 2,
    SPOT_SOURCE_DEEP = 3,
    SPOT_SOURCE_PLUGIN = 4,
    SPOT_SOURCE_WEB = 5
} spot_source;

/*
 * spot_result 中的字符串一律借用产出方（引擎条目 / 缓存记录）的内存，
 * 因此结果列表的生命周期不得长于产出方。
 */
typedef struct spot_result {
    uint64_t id;
    spot_item_kind kind;
    spot_source source;
    spot_match_kind match;
    uint32_t score;
    spot_str title;
    spot_str subtitle;
    spot_str target;
} spot_result;

typedef struct spot_result_list {
    spot_result* items;
    size_t count;
    size_t capacity;
} spot_result_list;

void spot_result_list_init(spot_result_list* list);
void spot_result_list_free(spot_result_list* list);
void spot_result_list_clear(spot_result_list* list);

spot_status spot_result_list_push(spot_result_list* list, const spot_result* result);

/* 稳定归并排序：score 降序，同分按 id 升序。 */
void spot_result_list_sort_by_score(spot_result_list* list);

/* 按 id 去重，保留得分最高的一条，其余顺序不变。返回移除数量。 */
size_t spot_result_list_dedup_by_id(spot_result_list* list);

void spot_result_list_truncate(spot_result_list* list, size_t limit);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_SEARCH_RESULT_H */
