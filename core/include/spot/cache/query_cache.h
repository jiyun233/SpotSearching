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
spot_query_cache* spot_query_cache_create(size_t max_queries);
void spot_query_cache_destroy(spot_query_cache* cache);

/* 记录一次使用；同一查询同一 id 会累加 use_count。 */
spot_status spot_query_cache_record(spot_query_cache* cache, spot_str query, const spot_cache_hit* hit,
                                    uint64_t now_unix);

/*
 * 查询命中的缓存条目，结果 source 固定为 SPOT_SOURCE_CACHE。
 * 命中会更新该查询的 LRU 时间戳。
 */
spot_status spot_query_cache_lookup(spot_query_cache* cache, spot_str query, size_t limit, uint64_t now_unix,
                                    spot_result_list* out);

/* 清理超过 max_age_seconds 未被访问的查询。返回移除的查询数。 */
size_t spot_query_cache_prune(spot_query_cache* cache, uint64_t now_unix, uint64_t max_age_seconds);

size_t spot_query_cache_size(const spot_query_cache* cache);
void spot_query_cache_clear(spot_query_cache* cache);

/*
 * 持久化：SQLite 快照（PRAGMA user_version = 1），单文件、使用默认回滚日志（不启用 WAL），
 * 整体写入在单个事务内完成。库中只保存数据，不含任何 UI 文案。
 *
 * 把整个缓存覆盖写入 utf8_path（同一路径先删除旧表再重建；空缓存也会写成合法空库）。
 * 失败返回 INVALID_ARGUMENT / IO / PARSE 等，事务回滚后保留文件上一次提交的内容。
 */
spot_status spot_query_cache_save(const spot_query_cache* cache, const char* utf8_path);

/*
 * 从 utf8_path 读取快照并整体替换缓存内容：
 *   - 文件不存在或无法只读打开返回 SPOT_ERR_NOT_FOUND，缓存保持不变；
 *   - 损坏、user_version 不是 1、非法行返回 SPOT_ERR_PARSE，缓存保持不变；
 *   - 成功时先构建临时缓存再整体替换；记录数不会超过创建缓存时的 max_queries，
 *     超出部分按 last_access 从旧到新淘汰（LRU 截断）；
 *   - 存储的 last_access / last_used 钳制到 [0, now_unix]，避免未来时间戳影响 LRU 与评分；
 *   - 成功时原有内容（包括条目）被完全替换。
 */
spot_status spot_query_cache_load(spot_query_cache* cache, const char* utf8_path, uint64_t now_unix);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_CACHE_QUERY_CACHE_H */
