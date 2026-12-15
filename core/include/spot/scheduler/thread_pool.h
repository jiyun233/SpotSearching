#ifndef SPOT_SCHEDULER_THREAD_POOL_H
#define SPOT_SCHEDULER_THREAD_POOL_H

#include <stddef.h>
#include <stdint.h>

#include "spot/common/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 取消源：可被多个任务共享的取消标志。
 * 引用计数由实现内部用原子/Interlocked 维护，跨线程传递时先 retain。
 */
typedef struct spot_cancel_source spot_cancel_source;

spot_cancel_source* spot_cancel_source_create(void);
void spot_cancel_source_retain(spot_cancel_source* source);
void spot_cancel_source_release(spot_cancel_source* source);
void spot_cancel_source_cancel(spot_cancel_source* source);
int spot_cancel_source_is_cancelled(const spot_cancel_source* source);

/*
 * 固定大小线程池。任务函数在 worker 线程执行，
 * 不得在其中触碰 UI 对象；结果通过事件队列/回调送回 UI 线程。
 */
typedef struct spot_thread_pool spot_thread_pool;

/* user 由调用方管理生命周期，任务执行前必须保持有效。 */
typedef void (*spot_task_fn)(void* user, const spot_cancel_source* cancel);

/* thread_count 取值 1..64；queue_capacity 为 0 时使用默认值 256。 */
spot_thread_pool* spot_thread_pool_create(size_t thread_count, size_t queue_capacity);
void spot_thread_pool_destroy(spot_thread_pool* pool);

/*
 * 提交任务。cancel 可为 NULL。
 * 队列满或池已关闭时返回对应错误码，调用方须自行决定重试或降级执行。
 */
spot_status spot_thread_pool_submit(spot_thread_pool* pool, spot_task_fn fn, void* user, spot_cancel_source* cancel);

/*
 * 带超时提交。timeout_ms == 0 等价于无超时。
 *   - 到截止时间后线程池会取消本次任务使用的取消源：cancel 为空时自动创建内部取消源
 *     并传给任务（任务需协作检查该取消源后尽快返回）；
 *   - 排队期间超时的任务不会再执行；正在执行的任务无法强杀，由任务协作退出；
 *   - 若传入共享 cancel 源，超时会取消该源，需要独立超时语义时请为每个任务传入独立取消源。
 */
spot_status spot_thread_pool_submit_with_timeout(spot_thread_pool* pool, spot_task_fn fn, void* user,
                                                 spot_cancel_source* cancel, uint32_t timeout_ms);

size_t spot_thread_pool_pending(const spot_thread_pool* pool);

/* 取消队列中尚未开始的任务（已在执行的任务需自行检查 cancel source）。 */
void spot_thread_pool_cancel_pending(spot_thread_pool* pool);

#ifdef __cplusplus
}
#endif

#endif /* SPOT_SCHEDULER_THREAD_POOL_H */
