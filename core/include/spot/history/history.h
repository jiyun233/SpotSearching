#ifndef SPOT_HISTORY_HISTORY_H
#define SPOT_HISTORY_HISTORY_H

#include <stddef.h>
#include <stdint.h>

#include "spot/common/status.h"
#include "spot/common/str.h"
#include "spot/search/result.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 查询历史 / 启动历史（SQLite 持久化）。
 *
 * 数据库模式（PRAGMA user_version = 1）：
 *   query_history(query TEXT PRIMARY KEY, last_used INTEGER NOT NULL, count INTEGER NOT NULL)
 *   launch_history(id INTEGER PRIMARY KEY, kind INTEGER NOT NULL, title TEXT NOT NULL,
 *                  subtitle TEXT NOT NULL, target TEXT NOT NULL, last_used INTEGER NOT NULL,
 *                  count INTEGER NOT NULL)
 *
 * 规则：
 *   - 同一查询 / 同一启动 id 再次记录时 upsert：count + 1、last_used 更新，启动历史同时更新
 *     kind 与文本字段；
 *   - 数据库使用 WAL + busy_timeout，同一句柄上的所有操作由句柄内的单锁串行化，可从多线程调用
 *     （销毁时调用方必须保证没有其他线程仍在使用该句柄）；
 *   - 遇到未来版本（user_version > 1）不重建、不修改数据，直接打开失败并返回 UNSUPPORTED。
 */

typedef struct spot_history spot_history;

/* 最近查询条目；query 借用 history 内部 arena。 */
typedef struct spot_history_query {
    spot_str query;
    uint64_t last_used_unix;
    uint64_t count;
} spot_history_query;

/* 最近启动条目；title/subtitle/target 借用 history 内部 arena。 */
typedef struct spot_history_launch {
    uint64_t id;
    spot_item_kind kind;
    spot_str title;
    spot_str subtitle;
    spot_str target;
    uint64_t last_used_unix;
    uint64_t count;
} spot_history_launch;

/* 打开或创建数据库（utf8_path 为 UTF-8）。失败返回 NULL；需要具体错误码时用 open_checked。 */
spot_history* spot_history_open(const char* utf8_path);

/*
 * 同 spot_history_open，但返回具体错误码：
 *   INVALID_ARGUMENT（路径为空或 out 为 NULL）、OUT_OF_MEMORY、IO（打不开或读写失败）、
 *   PARSE（文件不是数据库或已损坏）、UNSUPPORTED（user_version 高于当前版本）。
 */
spot_status spot_history_open_checked(const char* utf8_path, spot_history** out);

void spot_history_destroy(spot_history* history);

/* 记录一次查询：同一查询 upsert（count + 1、last_used = now_unix）。空 query 返回 INVALID_ARGUMENT。 */
spot_status spot_history_record_query(spot_history* history, spot_str query, uint64_t now_unix);

/*
 * 记录一次启动：同一 id upsert（count + 1、last_used = now_unix，更新 kind 与文本）。
 * id == 0 或 kind 不在 spot_item_kind 范围内返回 INVALID_ARGUMENT；
 * title/subtitle/target 允许为空（data 为 NULL 视为空串）。
 */
spot_status spot_history_record_launch(spot_history* history, uint64_t id, spot_item_kind kind, spot_str title,
                                       spot_str subtitle, spot_str target, uint64_t now_unix);

size_t spot_history_query_count(spot_history* history);
size_t spot_history_launch_count(spot_history* history);

/*
 * 最近列表：按 last_used 降序；last_used 相同时按稳定次序（查询按 query 字节序升序，启动按 id 升序）。
 *
 * 缓冲区约定：
 *   - count 必须非 NULL；仅当 capacity > 0 时 out 必须非 NULL；
 *   - *count 输出本次 limit 下应返回的条数 min(总条数, limit)；
 *   - 若 capacity 小于该条数，返回 SPOT_ERR_BUFFER_TOO_SMALL，*count 写入所需条数，out 不被写入
 *     （可先传 out = NULL、capacity = 0 测量）；
 *   - 成功时写入该条数并把实际写入条数写入 *count。
 *
 * 字符串所有权：out 里的 query/title/subtitle/target 借用 history 内部 arena，在下一次同一 history 的
 * recent_queries / recent_launches 调用或销毁后失效；需要长期持有必须自行复制。
 */
spot_status spot_history_recent_queries(spot_history* history, size_t limit, spot_history_query* out, size_t capacity,
                                        size_t* count);
spot_status spot_history_recent_launches(spot_history* history, size_t limit, spot_history_launch* out, size_t capacity,
                                         size_t* count);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_HISTORY_HISTORY_H */
