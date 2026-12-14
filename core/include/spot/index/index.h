#ifndef SPOT_INDEX_INDEX_H
#define SPOT_INDEX_INDEX_H

#include <stddef.h>
#include <stdint.h>

#include "spot/common/status.h"
#include "spot/common/str.h"
#include "spot/scheduler/thread_pool.h"
#include "spot/search/result.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 元数据表 + FTS5 虚表的 schema 版本。旧版本按迁移脚本升级；未知/未来版本另有处理（见 spot_index_open）。 */
#define SPOT_INDEX_SCHEMA_VERSION 2u

/*
 * L2 索引条目：只存元数据，不存文件内容（内容索引属于 P11）。
 * 字符串为借用，写入时同步复制进数据库，调用返回后即可释放。
 */
typedef struct spot_index_entry {
    uint64_t id; /* 全局唯一，须与 L1 使用同一套稳定 id 规则 */
    spot_item_kind kind;
    spot_str title;    /* 文件名 / 应用名 */
    spot_str subtitle; /* 父目录，可为空 */
    spot_str target;   /* 完整路径 */
    spot_str keywords; /* 空格分隔的别名，可为空 */
    uint64_t size_bytes;
    uint64_t mtime_unix;
} spot_index_entry;

typedef struct spot_index spot_index;

/*
 * 打开（必要时创建）索引数据库；path 为 UTF-8 文件路径。
 *
 * 并发约定（见 docs/architecture/boundaries.md 第 6 节）：
 *   - 内部一个写连接由索引模块自己串行化，外部模块不得直接写库；
 *   - 读操作从连接池借用独立连接，同一连接不会跨线程并发使用；
 *   - 所有函数可从任意线程调用；destroy 要求此时没有并发调用（C++ 侧用独占锁保证）。
 *
 * 失败返回 NULL，原因写入日志。
 */
spot_index* spot_index_open(const char* utf8_path);
void spot_index_destroy(spot_index* index);

/* 单事务批量写入；同 id 覆盖。count 为 0 时直接返回 SPOT_OK。 */
spot_status spot_index_upsert(spot_index* index, const spot_index_entry* entries, size_t count);

/* Synchronize one kind in a transaction. Rows of other kinds are preserved.
 * All entries must have this kind and nonzero IDs. An empty list removes the entire kind. */
spot_status spot_index_replace_kind(spot_index* index, spot_item_kind kind, const spot_index_entry* entries,
                                    size_t count);

spot_status spot_index_remove(spot_index* index, uint64_t id);

/* 清空全部条目（元数据与 FTS 索引在同一事务内更新）。 */
spot_status spot_index_clear(spot_index* index);

size_t spot_index_count(spot_index* index);

/* 读出实际落库的 schema 版本；缺失返回 SPOT_ERR_IO。 */
spot_status spot_index_schema_version(spot_index* index, uint32_t* out_version);

/*
 * L2 全文检索。out 由调用方初始化（spot_result_list_init）。
 * 结果按 score 降序、同分按 id 升序写入，最多 limit 条。
 *
 * 返回字符串借用索引内部的只读缓冲：下一次在这条线程上查询，或 destroy 之后失效，
 * 因此调用方需要在同一次调用内复制走需要保留的内容。
 */
spot_status spot_index_search(spot_index* index, spot_str query, uint64_t now_unix, size_t limit,
                              const spot_cancel_source* cancel, spot_result_list* out);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_INDEX_INDEX_H */
