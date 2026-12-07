# F05 L1 内存引擎

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f05-l1-内存引擎-x)

## 职责

在内存中保存"应用/命令"这类小规模、高频的候选项，并在一次按键内完成匹配与排序。
它不负责文件索引（那是 L2/L3），也不拥有字符串。

## 数据结构

```c
typedef struct spot_item {
    uint64_t id;               /* 全局唯一，跨来源不得重复 */
    spot_item_kind kind;
    spot_str title;            /* 借用，生命周期由调用方保证 */
    spot_str subtitle;
    spot_str target;           /* 路径 / URL / 命令 */
    spot_str keywords;         /* 空格分隔别名 */
    uint32_t use_count;
    uint64_t last_used_unix;
    int pinned;
} spot_item;
```

引擎内部是 `spot_item` 的动态数组；删除用"尾元素填补"，O(1)，不保序。
**借用字符串是刻意设计**：索引重建时不需要复制整张表，但调用方必须保证字符串活过引擎。

## 搜索流程

1. 空查询或 `limit == 0` → 返回空列表。
2. 逐条遍历：对标题(100%)、别名(95%)、副标题(90%)、目标路径(85%) 各跑一次 `spot_matcher_match`，
   取加权后的最高 quality 作为该条目的匹配强度；全字段未命中则跳过。
3. 用 `spot_scorer_score` 计算总分（来源固定 `FAST`，带入条目自身的使用频次/时间/pinned）。
4. 写入结果列表（字符串仍借用），最后统一 `sort → dedup → truncate`。
5. 每处理一条前检查取消源，命中则清空结果并返回 `SPOT_ERR_CANCELLED`。

## 复杂度

O(条目数 × 字段数 × 字符串长度)，无额外分配（除结果数组扩容）。
条目规模在 P3 预计为数百到数千，线性扫描足够；超过实测阈值（以 16ms 帧预算为准）
再引入倒排或前缀索引——不要提前优化。

## 边界

- 不持有字符串、不复制字符串，因此**不得**在引擎销毁后使用结果里的 `spot_str`。
- 不接受重复 id（返回 `ALREADY_EXISTS`），id 为 0 视为非法。
- 单线程访问；跨线程使用需外部加锁（当前由 SearchCoordinator 串行化）。

## 测试

`tests/core/test_engine.cpp`：命中、重复 id、删除后不可见、标题优先于路径、别名可搜、
上限与排序、pinned 优先、取消返回、空查询。
