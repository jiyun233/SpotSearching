#ifndef SPOT_CACHE_QUERY_CACHE_H
#define SPOT_CACHE_QUERY_CACHE_H

#include <stddef.h>
#include <stdint.h>

#include "spot/common/status.h"
#include "spot/common/str.h"
#include "spot/search/result.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * L0 缓存记录：某个查询文本下用户实际使用过的条目。
 * 缓存自己持有 title/subtitle/target 的副本，因此不依赖引擎条目生命周期。
 */
typedef struct spot_cache_hit {
    uint64_t id;
    spot_item_kind kind;
    spot_str title;
    spot_str subtitle;
    spot_str target;
    uint32_t use_count;
    uint64_t last_used_unix;
} spot_cache_hit;

typedef struct spot_query_cache spot_query_cache;

/* max_queries 为查询条目上限，超出后按 LRU 淘汰。 */
spot_query_cache *spot_query_cache_create(size_t max_queries);
void spot_query_cache_destroy(spot_query_cache *cache);

/* 记录一次使用；同一查询同一 id 会累加 use_count。 */
spot_status spot_query_cache_record(spot_query_cache *cache,
                                    spot_str query,
                                    const spot_cache_hit *hit,
                                    uint64_t now_unix);

/*
 * 查询命中的缓存条目，结果 source 固定为 SPOT_SOURCE_CACHE。
 * 命中会更新该查询的 LRU 时间戳。
 */
spot_status spot_query_cache_lookup(spot_query_cache *cache,
                                    spot_str query,
                                    size_t limit,
                                    uint64_t now_unix,
                                    spot_result_list *out);

/* 清理超过 max_age_seconds 未被访问的查询。返回移除的查询数。 */
size_t spot_query_cache_prune(spot_query_cache *cache, uint64_t now_unix, uint64_t max_age_seconds);

size_t spot_query_cache_size(const spot_query_cache *cache);
void spot_query_cache_clear(spot_query_cache *cache);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_CACHE_QUERY_CACHE_H */
