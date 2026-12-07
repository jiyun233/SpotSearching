# F04 评分与排序

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f04-评分与排序-x)

## 入口

```c
uint32_t spot_scorer_score(const spot_score_input *input, uint64_t now_unix);
```

`now_unix` 由调用方注入（不读系统时钟），保证排序可重现、测试确定。

## 分量

| 分量 | 上限 | 计算 |
| --- | --- | --- |
| 匹配 | 700 | `700 × quality / 1000` |
| 新鲜度 | 150 | ≤1 天 150 / ≤7 天 120 / ≤30 天 80 / ≤90 天 40 / ≤1 年 15 / 更早 0；从未使用 0 |
| 频次 | 120 | `120 × min(use_count,50) / 50` |
| 来源 | 30 | CACHE 30 / FAST 24 / INDEX 15 / PLUGIN 12 / DEEP 8 |
| 置顶 | +1100 | `pinned != 0` |

非置顶上限正好 1000，置顶下限 1100 > 1000，因此置顶项**无条件**排在非置顶之前。

权重常量集中在 `core/include/spot/search/scorer.h`，不允许散落到引擎里。

## 排序契约（`result.c`）

- 键：`score` 降序，同分 `id` 升序 → 全序，跨批次也稳定。
- 归并排序（稳定）；`malloc` 失败时退化为插入排序，属性不丢。
- `spot_result_list_dedup_by_id`：同一 `id` 保留最高分，其余位置顺序不变。
- `spot_result_list_truncate`：取前 N 条。

## 为什么不用浮点

分段常量 + 整数运算，结果可复现、无跨平台浮点差异；代价是曲线较硬，
后续若需要平滑衰减，用定点数替换并保持可测试性。

## 测试

`tests/core/test_scorer.cpp`：匹配分量主导、新鲜度分段、频次饱和、来源排序、置顶优先、空输入。
`tests/core/test_result_list.cpp`：扩容、稳定排序、去重保留高分、截断。
