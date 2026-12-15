# F07 线程池与取消

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f07-线程池与取消-x)

## 目标

把搜索、索引等任务固定在少量 worker 上，杜绝"每敲一个字符创建一个线程"，并支持任务超时取消。

## 组成

| 组件 | 说明 |
| --- | --- |
| `spot_cancel_source` | `LONG cancelled` + `LONG refs`，`Interlocked` 维护；可被多个任务共享 |
| `spot_thread_pool` | 固定线程数组 + SRWLOCK + 条件变量 + 环形队列 + 单定时线程 |
| `spot_task_fn` | `void (*)(void *user, const spot_cancel_source *cancel)` |
| 定时器数组 | 预分配 `thread_count + queue_capacity` 个条目，记录 `cancel`（额外持有一份引用）、`deadline_ms`、`seq` |

## 提交与执行

1. `submit` / `submit_with_timeout` 在锁内检查：已关闭 → `CANCELLED`；队列满 → `BUFFER_TOO_SMALL`；
   否则入队并为任务持有的取消源 `retain`；`timeout_ms > 0` 时再为定时器条目 `retain` 一次并记录截止时间。
2. `timeout_ms == 0` 等价于无超时，行为与原 `submit` 一致。
3. `timeout_ms > 0` 且调用方传 `cancel` 为空时，池创建内部取消源并传给任务（任务需协作检查）；调用方传入共享取消源时，超时会取消该源。
4. worker 取得任务后检查 `task.cancelled`、取消源状态与 `GetTickCount64() >= deadline`：任一成立则跳过执行，
   超时任务会先取消其取消源；任务结束后移除自己的定时器条目并释放任务引用。
5. 单定时线程等待最早截止时间，到点后取消对应取消源并释放定时器引用；任务正常完成时由 worker 移除条目，
   避免定时器再触碰已结束任务。
6. 队列空且未关闭时在条件变量上等待；销毁时置 `shutting_down` 并唤醒工作线程与定时线程。

## 超时语义

- **排队超时**：任务到点仍未开始执行 → 取消源被取消，worker 之后跳过该任务（不会执行任务体）。
- **执行中超时**：任务体无法被强杀，线程池通过取消源通知；任务应定期检查 `spot_cancel_source_is_cancelled` 并尽快返回。
- 定时器条目与任务各自持有一份取消源引用，引用计数保证超时/完成竞态下取消源不会提前释放。
- 销毁线程池会等待定时线程与全部 worker 退出，并释放未执行任务及未触发定时器持有的引用。

## 背压策略（重要）

队列**有界**，满时立即失败而不是阻塞 UI 线程。上层（SearchCoordinator）的策略是：
记录警告 → 在同线程内联执行该任务。这样既不会丢结果，也不会无限堆积。

`tests/core/test_thread_pool.cpp` 因此用 `capacity=512 / 200 个任务`，
而不是让容量小于批量规模——那是契约外的用法。

## 生命周期

- `destroy` 会等待所有 worker 与定时线程退出，并释放队列中未执行任务及未触发定时器持有的取消源引用。
- coordinator 必须在 pool 之前销毁（`AppServices` 的成员顺序与析构函数已保证）。
- 任务体不得触碰 UI 对象，必须在 worker 内自行检查取消。

## 限制

- 无任务优先级；执行中的任务没有抢占式中断，超时依赖任务协作检查取消源。
- `spot_thread_pool_pending` 通过类型转换复用锁，只读且短暂，不参与任务或定时路径。
- 定时器数组容量与 `thread_count + queue_capacity` 对齐；若两者都占满且全部带超时（极端情况）仍可容纳。

## 测试

`tests/core/test_thread_pool.cpp`：非法配置、全部执行、取消跳过、空指针防御、取消源引用计数；
新增运行中任务超时协作取消（含时间下界）、无调用方取消源时提供内部取消源、排队超时任务跳过、
`timeout_ms = 0` 正常提交与非法参数。
