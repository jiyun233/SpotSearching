# F10 渐进式搜索调度

**状态**：已完成（L0/L1） · 对应清单：[todolist](../planning/todolist.md#f10-渐进式搜索调度-x)

## 职责

把"一次按键"拆成若干可取消、可丢弃、按优先级到达的批次，并保证旧查询的结果永远不会污染新查询。

## 时序

```
UI 线程                          worker 线程
─────────                        ───────────
Submit(query, sink)
 ├─ query_id = ++last_query_id
 ├─ 取消上一个 CancelSource
 ├─ L0 cache.lookup ──► sink(batch{CACHE, final=false})
 └─ pool.submit(job) ───────────► engine.search(...)
                                   ├─ 取消? 丢弃
                                   ├─ query_id != last? 丢弃
                                   └─ sink(batch{FAST, final=true})
```

## 关键不变量

| 不变量 | 实现位置 |
| --- | --- |
| 每个查询有唯一递增 `query_id` | `Submit` 内 `last_query_id_` 自增（持锁） |
| 旧批次一律丢弃 | `Emit` 与 `RunJob` 双重校验 `IsCurrent` |
| 新查询取消旧查询 | `Submit` 里 `active_cancel_->cancel()` |
| 队列满不丢结果 | `submit` 失败 → 同线程 `RunJob` 内联执行 |
| sink 可能在 worker 线程 | 由 UI 层 `DispatcherQueue` 负责切线程 |

## 生命周期与依赖

- 不拥有 `Engine` / `QueryCache`，调用方保证其生命周期更长。
- 线程池为 `shared_ptr`，可为 `nullptr`（测试与降级路径：全部内联同步执行）。
- 析构会调用 `Shutdown()`：置关闭标志、取消当前查询、清空 sink。关闭后 `Submit` 返回 0。

## 批次语义

- `spot_source` 标识来源层，UI 用它显示来源徽标。
- `is_final` 标识该查询在该层"已经出完"，目前只有 L1 批次为 true。
- 同一 `query_id` 的多个批次由 ViewModel 合并（按 id 保留高分），不允许 UI 直接覆盖。

## 扩展点

- **L2**：在数据库可用后（F17）插入 `SPOT_SOURCE_INDEX` 批次，`is_final` 仍由 L1 决定，
  或改为"最后一个完成的层"置 final——需要先统一语义再改。
- **L3**：实现 `spot::services::DeepSearchSource`（`Name` + `Search(query, cancel, out)`），
  结果并入同一批次序列；禁止直接访问 Engine/Cache 内部状态。
- **融合重评分**：跨层去重目前靠 id，若未来同一实体来自不同层且 id 不同，需要在 Coordinator 做
  "规范化 key → 合并"（F25 一并设计）。

## 测试

`tests/services/test_search_coordinator.cpp`：内联批次、空查询、缓存批次先于 L1、
新查询使旧 id 失效、结果上限、关闭后提交返回 0。
`tests/ui/test_launcher_view_model.cpp`：批次合并、新查询清空、选中钳制、重置。
