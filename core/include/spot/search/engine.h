#ifndef SPOT_SEARCH_ENGINE_H
#define SPOT_SEARCH_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "spot/common/status.h"
#include "spot/common/str.h"
#include "spot/search/result.h"
#include "spot/scheduler/thread_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * L1 快速索引条目。字符串字段为借用，调用方必须保证其生命周期覆盖引擎存续期。
 * 引擎不做深拷贝，这样重启索引不需要重新分配整张表。
 */
typedef struct spot_item {
    uint64_t id; /* 全局唯一，跨来源不得重复 */
    spot_item_kind kind;
    spot_str title;    /* 主标题，评分权重最高 */
    spot_str subtitle; /* 可为空 */
    spot_str target;   /* 路径 / URL / 命令行 */
    spot_str keywords; /* 别名，空格分隔；可为空 */
    uint32_t use_count;
    uint64_t last_used_unix;
    int pinned;
} spot_item;

typedef struct spot_fast_engine spot_fast_engine;

/*
 * 条目数达到该阈值后，引擎维护「折叠码点 + 拼音字母」倒排索引：
 * 查询先取最小倒排表并用 Bloom 位图过滤候选，再由完整匹配器确认规则与质量，
 * 保证结果与线性扫描完全一致。
 */
#define SPOT_FAST_ENGINE_INDEX_THRESHOLD 256u

spot_fast_engine* spot_fast_engine_create(void);
void spot_fast_engine_destroy(spot_fast_engine* engine);

spot_status spot_fast_engine_add(spot_fast_engine* engine, const spot_item* item);
spot_status spot_fast_engine_remove(spot_fast_engine* engine, uint64_t id);
size_t spot_fast_engine_size(const spot_fast_engine* engine);

/*
 * 在 L1 索引内检索。out 由调用方初始化（spot_result_list_init），
 * 结果按 score 降序、同分按 id 升序写入，最多 limit 条。
 * cancel 可为 NULL；命中取消时返回 SPOT_ERR_CANCELLED，out 中已有内容由调用方清理。
 */
spot_status spot_fast_engine_search(const spot_fast_engine* engine, spot_str query, uint64_t now_unix, size_t limit,
                                    const spot_cancel_source* cancel, spot_result_list* out);

/* 当前是否已建立倒排索引（达到阈值后；用于测试与诊断）。 */
int spot_fast_engine_index_active(const spot_fast_engine* engine);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_SEARCH_ENGINE_H */
