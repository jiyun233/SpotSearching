# F06 L0 查询缓存

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f06-l0-查询缓存-x)

## 职责

记住"用户曾经为某个查询选择了什么"，在下一次输入同样前缀时**同步**给出即时结果，
是渐进式搜索里最先出结果的一层。

## 数据结构

```
spot_query_cache
├─ buckets[]           链式哈希，bucket_count = next_pow2(max_records × 2)
└─ cache_record        每个查询一条
   ├─ key (owned)      原样保存的查询文本
   ├─ entries[]        该查询下用户用过的条目（id/kind/title/subtitle/target 副本）
   └─ last_access      用于 LRU 与剪枝
```

缓存**自持字符串副本**，所以它可以比引擎活得久，也可以跨索引重建保留。

## 行为

| 操作 | 语义 |
| --- | --- |
| `record` | 同一查询同一 id 累加 `use_count` 并刷新时间；新条目追加 |
| `lookup` | 按 ASCII 大小写不敏感匹配 key；命中后刷新 LRU；产出 `SPOT_SOURCE_CACHE` 的结果 |
| 命中评分 | 视为 `quality = 1000`（用户曾明确选择过），带缓存来源权重 |
| 淘汰 | 记录数超过上限时，扫描全局 `last_access` 最旧的一条移除（O(n)，规模小可接受） |
| `prune` | 删除超过 `max_age_seconds` 未访问的查询 |
| `clear` | 释放全部条目（销毁时调用） |

## 与评分的关系

缓存命中不代表"永远最高分"：`CACHE` 来源加成只有 30 分，真正的排序仍由
匹配质量 + 频次 + 新鲜度决定。这样可以避免"一次误选永久压制"。

## 线程模型

单线程使用（Submit 所在的 UI 线程）。`lookup` 会修改 LRU 时间戳，因此参数不是 `const`。
L1 任务在 worker 线程执行且不触碰缓存，所以无锁是安全的。

## 测试

`tests/core/test_query_cache.cpp`：记录后命中、大小写不敏感、未命中返回空、
重复记录累加、LRU 淘汰最旧、按时间剪枝、非法参数。

## 待办

- 持久化到 SQLite（F21），启动时回填。
- 记录维度从"查询文本"扩展到"查询前缀"需要先做实测，避免缓存命中反而变慢。
