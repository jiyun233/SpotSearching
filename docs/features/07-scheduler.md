# F07 线程池与取消

**状态**：已完成 · 对应清单：[todolist](../planning/todolist.md#f07-线程池与取消-x)

## 目标

把搜索、索引等任务固定在少量 worker 上，杜绝"每敲一个字符创建一个线程"。

## 组成

| 组件 | 说明 |
| --- | --- |
| `spot_cancel_source` | `LONG cancelled` + `LONG refs`，`Interlocked` 维护；可被多个任务共享 |
| `spot_thread_pool` | 固定线程数组 + SRWLOCK + CONDITION_VARIABLE + 环形队列 |
| `spot_task_fn` | `void (*)(void *user, const spot_cancel_source *cancel)` |

## 提交与执行

1. `submit` 在锁内检查：已关闭 → `CANCELLED`；队列满 → `BUFFER_TOO_SMALL`；否则入队并 `retain` 取消源。
2. worker 取得任务后先看 `task.cancelled` 与取消源状态，两者任一为真就跳过执行，但**仍会 release**。
3. 队列空且未关闭时在条件变量上等待；销毁时置 `shutting_down` 并 `WakeAll`。

## 背压策略（重要）

队列**有界**，满时立即失败而不是阻塞 UI 线程。上层（SearchCoordinator）的策略是：
记录警告 → 在同线程内联执行该任务。这样既不会丢结果，也不会无限堆积。

`tests/core/test_thread_pool.cpp` 因此用 `capacity=512 / 200 个任务`，
而不是让容量小于批量规模——那是契约外的用法。

## 生命周期

- `destroy` 会等待所有 worker 退出，并释放队列中未执行任务持有的取消源引用。
- coordinator 必须在 pool 之前销毁（`AppServices` 的成员顺序与析构函数已保证）。
- 任务体不得触碰 UI 对象，必须在 worker 内自行检查取消。

## 限制

- 无任务优先级、无超时。索引任务需要超时/暂停时（F17）在本模块扩展，而不是另起线程模型。
- `spot_thread_pool_pending` 通过类型转换复用锁，只读且短暂，不参与任务路径。
