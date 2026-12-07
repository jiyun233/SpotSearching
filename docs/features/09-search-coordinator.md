# F10 渐进式搜索调度

**状态**：已完成（L0/L1/L2） · 对应清单：[todolist](../planning/todolist.md#f10-渐进式搜索调度-x)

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
 └─ 替换 pending query ─────────► 唯一调度回调取最新查询
     （仅首次排入池）               └─ engine.search(...)
                                   ├─ 取消? 丢弃
                                   ├─ query_id != last? 丢弃
                                   ├─ sink(batch{FAST, final = 无 L2})
                                   ├─ index.search(...)   ← 仅当 SetIndexSource 过
                                   ├─ 取消 / 旧 id? 丢弃
                                   └─ sink(batch{INDEX, final=true})
```

## 关键不变量

| 不变量 | 实现位置 |
| --- | --- |
| 每个查询有唯一递增 `query_id` | `Submit` 内 `last_query_id_` 自增（持锁） |
| 旧批次一律丢弃 | `Search` 与 `Emit` 校验 Query ID/取消状态，ViewModel 校验输入代次 |
| 新查询取消旧查询 | `Submit` 里 `active_cancel_->cancel()` |
| 不积压过期查询 | 一个 coordinator 最多排一个回调，未执行查询只保留最新一次 |
| 队列满不阻塞 UI | `submit` 失败记录警告并返回 0，禁止内联搜索 |
| sink 可能在 worker 线程 | 由 UI 层 `DispatcherQueue` 负责切线程 |

## 生命周期与依赖

- 不拥有 `Engine` / `QueryCache` / `SqliteIndex`，调用方保证其生命周期更长。
- 索引源通过 `SetIndexSource()` 注入（可为空），未注入时行为与 F10 完全一致。
- 线程池为 `shared_ptr`，仅测试/无 UI 调用方可显式传 `nullptr` 使用同步模式。
- 析构会调用 `Shutdown()`：置关闭标志、取消当前查询、清空 sink。关闭后 `Submit` 返回 0。
- 析构还会等待已排入的调度回调结束；回调不向线程池传取消源，避免池跳过回调后遗留状态。
  取消只作用于实际查询，已排队回调仍会执行清理。原始 Job 不再逐次分配给池，避免取消造成载荷泄漏。

## 批次语义

- `spot_source` 标识来源层，UI 用它显示来源徽标（缓存 / 快速 / 索引）。
- `is_final` 表示"这次查询不会再来了"：没有 L2 时 L1 批次为 true；注入 L2 后 L1 为 false，
  L2 批次为 true。L2 检索失败只记警告，仍会补一个空的 final 批次，避免 UI 一直等。
- 同一 `query_id` 的多个批次由 ViewModel 合并（按 id 保留高分），不允许 UI 直接覆盖。

## 扩展点

- **L2**：已接入（F17），`SPOT_SOURCE_INDEX` 批次在 L1 之后补齐，final 落在最后一层。
- **L3**：实现 `spot::services::DeepSearchSource`（`Name` + `Search(query, cancel, out)`），
  结果并入同一批次序列；禁止直接访问 Engine/Cache 内部状态。
- **融合重评分**：跨层去重目前靠 id，若未来同一实体来自不同层且 id 不同，需要在 Coordinator 做
  "规范化 key → 合并"（F25 一并设计）。

## 测试

`tests/services/test_search_coordinator.cpp`：内联批次、空查询、缓存批次先于 L1、
新查询使旧 id 失效、结果上限、关闭后提交返回 0、L2 批次 final 且与 L1 分离。
另有固定 worker 门闩测试：连续 1000 次输入仅保留一个排队回调、满队列拒绝而不内联、
共享池存活时 coordinator 析构等待已排队回调、缓存回调中取消可阻止后续批次。
`tests/ui/test_launcher_view_model.cpp`：批次合并、新查询清空、选中钳制、重置、总结果数限制，
以及旧回调资源查找被阻塞时 Reset/新输入仍能推进并丢弃旧批次。
