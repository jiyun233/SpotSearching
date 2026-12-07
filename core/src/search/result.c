#include "spot/search/result.h"

#include <stdlib.h>
#include <string.h>

void spot_result_list_init(spot_result_list *list)
{
    if (list == NULL) {
        return;
    }
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

void spot_result_list_free(spot_result_list *list)
{
    if (list == NULL) {
        return;
    }
    free(list->items);
    spot_result_list_init(list);
}

void spot_result_list_clear(spot_result_list *list)
{
    if (list == NULL) {
        return;
    }
    list->count = 0;
}

spot_status spot_result_list_push(spot_result_list *list, const spot_result *result)
{
    if (list == NULL || result == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }
    if (list->count == list->capacity) {
        size_t next_capacity = list->capacity == 0 ? 16 : list->capacity * 2;
        spot_result *grown = (spot_result *)realloc(list->items, next_capacity * sizeof(spot_result));
        if (grown == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        list->items = grown;
        list->capacity = next_capacity;
    }
    list->items[list->count] = *result;
    ++list->count;
    return SPOT_OK;
}

/* score 降序，其次 id 升序；两者都相等时保持插入顺序（稳定）。 */
static int comes_before(const spot_result *a, const spot_result *b)
{
    if (a->score != b->score) {
        return a->score > b->score;
    }
    return a->id < b->id;
}

static void insertion_sort(spot_result *items, size_t count)
{
    size_t i;

    for (i = 1; i < count; ++i) {
        spot_result key = items[i];
        size_t j = i;
        while (j > 0 && comes_before(&key, &items[j - 1])) {
            items[j] = items[j - 1];
            --j;
        }
        items[j] = key;
    }
}

static void merge_sort(spot_result *items, spot_result *scratch, size_t count)
{
    size_t mid;
    size_t left;
    size_t right;
    size_t out;

    if (count < 2) {
        return;
    }
    mid = count / 2;
    merge_sort(items, scratch, mid);
    merge_sort(items + mid, scratch, count - mid);

    left = 0;
    right = mid;
    out = 0;
    while (left < mid && right < count) {
        if (comes_before(&items[right], &items[left])) {
            scratch[out++] = items[right++];
        } else {
            scratch[out++] = items[left++];
        }
    }
    while (left < mid) {
        scratch[out++] = items[left++];
    }
    while (right < count) {
        scratch[out++] = items[right++];
    }
    memcpy(items, scratch, count * sizeof(spot_result));
}

void spot_result_list_sort_by_score(spot_result_list *list)
{
    spot_result *scratch;

    if (list == NULL || list->count < 2) {
        return;
    }
    scratch = (spot_result *)malloc(list->count * sizeof(spot_result));
    if (scratch == NULL) {
        /* 内存不足时退化为稳定插入排序，保证排序属性不丢失。 */
        insertion_sort(list->items, list->count);
        return;
    }
    merge_sort(list->items, scratch, list->count);
    free(scratch);
}

size_t spot_result_list_dedup_by_id(spot_result_list *list)
{
    size_t read;
    size_t write = 0;
    size_t removed = 0;

    if (list == NULL || list->count < 2) {
        return 0;
    }

    for (read = 0; read < list->count; ++read) {
        size_t k;
        int duplicate_index = -1;

        for (k = 0; k < write; ++k) {
            if (list->items[k].id == list->items[read].id) {
                duplicate_index = (int)k;
                break;
            }
        }

        if (duplicate_index < 0) {
            if (write != read) {
                list->items[write] = list->items[read];
            }
            ++write;
        } else {
            /* 同一 id 保留得分更高的一条，位置不变。 */
            if (list->items[read].score > list->items[(size_t)duplicate_index].score) {
                list->items[(size_t)duplicate_index] = list->items[read];
            }
            ++removed;
        }
    }

    list->count = write;
    return removed;
}

void spot_result_list_truncate(spot_result_list *list, size_t limit)
{
    if (list == NULL) {
        return;
    }
    if (limit < list->count) {
        list->count = limit;
    }
}
