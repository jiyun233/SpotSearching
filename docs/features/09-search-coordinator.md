# F10 渐进式搜索调度

**状态**：已完成（L0/L1/L2/L3 与跨层融合重评分） · 对应清单：[todolist](../planning/todolist.md#f10-渐进式搜索调度-x)

## 职责

把"一次按键"拆成若干可取消、可丢弃、按优先级到达的批次，并保证旧查询的结果永远不会污染新查询；
同一实体来自不同层时由 Search Fusion 统一去重、重评分并保留来源标签。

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
                                   ├─ sink(batch{FAST, final = 无 L2/L3})
                                   ├─ index.search(...)   ← 仅当 SetIndexSource 过
                                   ├─ sink(batch{INDEX, final = 无 L3})
                                   └─ 每个 L3 源依次 Search → sink(batch{DEEP, final = 最后源})
```

## 关键不变量

| 不变量 | 实现位置 |
| --- | --- |
| 每个查询有唯一递增 `query_id` | `Submit` 内 `last_query_id_` 自增（持锁） |
| 旧批次一律丢弃 | `Search` 与 `Emit` 校验 Query ID/取消状态，ViewModel 校验输入代次 |
| 新查询取消旧查询 | `Submit` 里 `active_cancel_->cancel()` |
| 不积压过期查询 | 一个 coordinator 最多排一个回调，未执行查询只保留最新一次 |
| 队列满不阻塞 UI | `submit` 失败记录警告并返回 0，禁止内联搜索 |
| 数据源按名称唯一 | `AddDeepSource` 同名替换，`RemoveDeepSource` 按 `Name()` 移除 |
| sink 可能在 worker 线程 | 由 UI 层 `DispatcherQueue` 负责切线程 |

## 生命周期与依赖

- 不拥有 `Engine` / `QueryCache` / `SqliteIndex` / 深度源，调用方保证其生命周期更长。
- 索引源通过 `SetIndexSource()` 注入（可为空），未注入时行为与 F10 完全一致。
- 线程池为 `shared_ptr`，仅测试/无 UI 调用方可显式传 `nullptr` 使用同步模式。
- 析构会调用 `Shutdown()`：置关闭标志、取消当前查询、清空 sink。关闭后 `Submit` 返回 0。
- 析构还会等待已排入的调度回调结束；回调不向线程池传取消源，避免池跳过回调后遗留状态。
  取消只作用于实际查询，已排队回调仍会执行清理。原始 Job 不再逐次分配给池，避免取消造成载荷泄漏。
- `Refresh()` 仅在当前查询未被取消且非空时重新提交同一查询，保留 sink，并分配新的 Query ID。

## 批次语义

- `spot_source` 标识来源层，UI 用它显示来源徽标（缓存 / 快速 / 索引 / 深度 / 插件 / 网络）。
- `is_final` 表示"这次查询不会再来了"：没有 L2/L3 时 L1 批次为 true；有 L2 时 L1 为 false；
  有 L3 时 L2 为 false、最后一个 L3 源批次为 true。L2/深度源检索失败只记警告并补空批次，避免 UI 一直等。
- 同一 `query_id` 的多个批次由 ViewModel 保留原始候选后统一融合：按规范化 key 去重、重评分并截断；
  不允许 UI 直接覆盖。

## L3 数据源（均已接入）

| AppServices 注册源 | 实现 | 说明 |
| --- | --- | --- |
| 原生文件源 `native_files` | `FileIndexService`（`SetFileSource`） | 内存快照分片检索，受 `files` 偏好控制 |
| Windows Search | `WindowsSearchSource`（F19） | OLE DB `Search.CollatorDSO`；不可用时静默跳过 |
| 语义搜索 `llm_semantic` | `SemanticSearchService`（F29） | 需 AI 配置与显式授权；仅带触发前缀时请求 |
| 文件内容向量 `embedding_search` | `EmbeddingSearchService`（F25） | 授权目录内容向量检索；关闭/未授权零请求 |
| 网络搜索 `web_search` | `WebSearchService`（F26） | 默认关闭；开启时 Bing RSS（+可选 AI 摘要） |
| 插件 `plugins` | `PluginSearchSource`（F27） | 独立工作进程执行；经 `PluginHost` 注入 |

## 跨层融合重评分（Search Fusion）

- `services/src/search_fusion.cpp` 的 `FuseSearchResults` 同时服务 ViewModel 与测试：
  1. `SearchFusionKey` 规范化：文件/应用按规范化路径 `StablePathId`，网页按小写且去尾斜杠 URL，否则按标题；
  2. 同 key 只保留原始 score 更高的一条（同分保留来源层级更高者），并记录出现过的不同 `spot_source` 位图；
  3. 共识重评分：不同来源数 `N > 1` 时加 `min((N-1) × 25, 75)` 分
     （`kFusionAgreementBonus` / `kFusionAgreementBonusMax`）；
  4. 按重评分后 score 降序、同分 id 升序排序并截断到 limit；条目 `source` 原样保留。
- 函数幂等：已融合结果每个 key 只剩一个来源，再次调用不会重复加分。
- `LauncherViewModel` 的 `raw_items_` 保留**未融合**的跨层原始候选，每批到达时完整重算融合，
  因此后续批次带来的更高分或新来源会正确提升共识分，而不会在旧融合结果上重复加分。
- Coordinator 保持按层增量发射批次（不改成累积快照），保证各层 `is_final` 与偏好过滤语义稳定。

## 测试

`tests/services/test_search_coordinator.cpp`：内联批次、空查询、缓存批次先于 L1、
新查询使旧 id 失效、结果上限、关闭后提交返回 0、L2 批次 final 且与 L1 分离、偏好刷新过滤、
L1+L3 跨层重复路径融合与共识分、固定 worker 门闩（1000 次输入仅保留一个排队回调、满队列拒绝不内联、
共享池析构等待、回调取消）。
`tests/services/test_deep_search.cpp`：L3 最终批次与上限、旧查询取消、失败源补空 final 批次、
ViewModel 合并、Refresh 行为、同名数据源替换、多批次原始候选重评分。
`tests/services/test_f25_embedding.cpp`：Search Fusion 规范化 key、来源层级决胜、跨来源共识加成、
同来源不加分与幂等性，以及 ViewModel 融合重评分。
`tests/ui/test_launcher_view_model.cpp`：批次合并、新查询清空、选中钳制、重置、总结果数限制，
以及旧回调资源查找被阻塞时 Reset/新输入仍能推进并丢弃旧批次。
