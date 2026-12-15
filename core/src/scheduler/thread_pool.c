#include "spot/scheduler/thread_pool.h"

#if !defined(_WIN32)
#error "spot_thread_pool 目前只提供 Windows 实现（SRWLOCK + CONDITION_VARIABLE）"
#endif

#include <windows.h>

#include <stdlib.h>

#define SPOT_THREAD_POOL_MAX_THREADS 64u
#define SPOT_THREAD_POOL_DEFAULT_QUEUE 256u

struct spot_cancel_source {
    volatile LONG cancelled;
    volatile LONG refs;
};

typedef struct pool_task {
    spot_task_fn fn;
    void* user;
    spot_cancel_source* cancel; /* 生效的取消源：任务执行期间的引用（含内部取消源） */
    uint64_t seq;
    ULONGLONG deadline_ms; /* 0 表示无超时 */
    int cancelled;
} pool_task;

typedef struct pool_timer {
    spot_cancel_source* cancel; /* 定时器条目持有的额外引用 */
    ULONGLONG deadline_ms;
    uint64_t seq;
    int active;
} pool_timer;

struct spot_thread_pool {
    HANDLE threads[SPOT_THREAD_POOL_MAX_THREADS];
    size_t thread_count;
    HANDLE timer_thread;

    SRWLOCK lock;
    CONDITION_VARIABLE work_available;
    CONDITION_VARIABLE timer_changed;

    pool_task* queue;
    size_t capacity;
    size_t head;
    size_t pending;
    int shutting_down;

    pool_timer* timers;
    size_t timer_capacity;
    uint64_t next_seq;
};

spot_cancel_source* spot_cancel_source_create(void) {
    spot_cancel_source* source = (spot_cancel_source*)calloc(1, sizeof(spot_cancel_source));

    if (source != NULL) {
        source->refs = 1;
        source->cancelled = 0;
    }
    return source;
}

void spot_cancel_source_retain(spot_cancel_source* source) {
    if (source == NULL) {
        return;
    }
    InterlockedIncrement(&source->refs);
}

void spot_cancel_source_release(spot_cancel_source* source) {
    if (source == NULL) {
        return;
    }
    if (InterlockedDecrement(&source->refs) == 0) {
        free(source);
    }
}

void spot_cancel_source_cancel(spot_cancel_source* source) {
    if (source == NULL) {
        return;
    }
    InterlockedExchange(&source->cancelled, 1);
}

int spot_cancel_source_is_cancelled(const spot_cancel_source* source) {
    if (source == NULL) {
        return 0;
    }
    /* LONG 在 x86/x64 上的对齐读取是原子的，这里只需要最终一致。 */
    return source->cancelled != 0;
}

static void remove_timer_locked(spot_thread_pool* pool, uint64_t seq) {
    size_t i;

    for (i = 0; i < pool->timer_capacity; ++i) {
        pool_timer* timer = &pool->timers[i];
        if (timer->active && timer->seq == seq) {
            spot_cancel_source* cancel = timer->cancel;
            timer->active = 0;
            timer->cancel = NULL;
            spot_cancel_source_release(cancel);
            return;
        }
    }
}

static DWORD WINAPI worker_main(LPVOID parameter) {
    spot_thread_pool* pool = (spot_thread_pool*)parameter;

    for (;;) {
        pool_task task;
        int expired;

        AcquireSRWLockExclusive(&pool->lock);
        while (pool->pending == 0 && !pool->shutting_down) {
            SleepConditionVariableSRW(&pool->work_available, &pool->lock, INFINITE, 0);
        }
        if (pool->pending == 0 && pool->shutting_down) {
            ReleaseSRWLockExclusive(&pool->lock);
            break;
        }

        task = pool->queue[pool->head];
        pool->head = (pool->head + 1) % pool->capacity;
        --pool->pending;
        ReleaseSRWLockExclusive(&pool->lock);

        expired = task.deadline_ms != 0 && GetTickCount64() >= task.deadline_ms;
        if (expired) {
            spot_cancel_source_cancel(task.cancel);
        }
        if (!task.cancelled && !spot_cancel_source_is_cancelled(task.cancel) && !expired) {
            task.fn(task.user, task.cancel);
        }
        if (task.deadline_ms != 0) {
            AcquireSRWLockExclusive(&pool->lock);
            remove_timer_locked(pool, task.seq);
            ReleaseSRWLockExclusive(&pool->lock);
        }
        spot_cancel_source_release(task.cancel);
    }
    return 0;
}

/* 单个定时线程：在截止时间取消任务的生效取消源并释放定时器引用。 */
static DWORD WINAPI timer_main(LPVOID parameter) {
    spot_thread_pool* pool = (spot_thread_pool*)parameter;

    for (;;) {
        AcquireSRWLockExclusive(&pool->lock);
        for (;;) {
            ULONGLONG now;
            ULONGLONG earliest = UINT64_MAX;
            size_t i;

            if (pool->shutting_down) {
                ReleaseSRWLockExclusive(&pool->lock);
                return 0;
            }
            now = GetTickCount64();
            for (i = 0; i < pool->timer_capacity; ++i) {
                pool_timer* timer = &pool->timers[i];
                if (!timer->active) {
                    continue;
                }
                if (timer->deadline_ms <= now) {
                    spot_cancel_source* cancel = timer->cancel;
                    timer->active = 0;
                    timer->cancel = NULL;
                    spot_cancel_source_cancel(cancel);
                    spot_cancel_source_release(cancel);
                    continue;
                }
                if (timer->deadline_ms < earliest) {
                    earliest = timer->deadline_ms;
                }
            }
            if (earliest == UINT64_MAX) {
                SleepConditionVariableSRW(&pool->timer_changed, &pool->lock, INFINITE, 0);
                continue;
            }
            now = GetTickCount64();
            if (earliest <= now) {
                continue;
            }
            {
                const ULONGLONG delta = earliest - now;
                const DWORD wait_ms = delta > 0xFFFFFFFFu ? 0xFFFFFFFFu : (DWORD)delta;
                SleepConditionVariableSRW(&pool->timer_changed, &pool->lock, wait_ms, 0);
            }
        }
    }
}

spot_thread_pool* spot_thread_pool_create(size_t thread_count, size_t queue_capacity) {
    spot_thread_pool* pool;
    size_t i;

    if (thread_count == 0 || thread_count > SPOT_THREAD_POOL_MAX_THREADS) {
        return NULL;
    }

    pool = (spot_thread_pool*)calloc(1, sizeof(spot_thread_pool));
    if (pool == NULL) {
        return NULL;
    }

    pool->capacity = queue_capacity == 0 ? SPOT_THREAD_POOL_DEFAULT_QUEUE : queue_capacity;
    pool->queue = (pool_task*)calloc(pool->capacity, sizeof(pool_task));
    pool->timer_capacity = thread_count + pool->capacity;
    pool->timers = (pool_timer*)calloc(pool->timer_capacity, sizeof(pool_timer));
    if (pool->queue == NULL || pool->timers == NULL) {
        free(pool->queue);
        free(pool->timers);
        free(pool);
        return NULL;
    }

    InitializeSRWLock(&pool->lock);
    InitializeConditionVariable(&pool->work_available);
    InitializeConditionVariable(&pool->timer_changed);

    pool->timer_thread = CreateThread(NULL, 0, timer_main, pool, 0, NULL);
    if (pool->timer_thread == NULL) {
        free(pool->queue);
        free(pool->timers);
        free(pool);
        return NULL;
    }

    for (i = 0; i < thread_count; ++i) {
        HANDLE thread = CreateThread(NULL, 0, worker_main, pool, 0, NULL);
        if (thread == NULL) {
            break;
        }
        pool->threads[pool->thread_count] = thread;
        ++pool->thread_count;
    }

    if (pool->thread_count == 0) {
        AcquireSRWLockExclusive(&pool->lock);
        pool->shutting_down = 1;
        ReleaseSRWLockExclusive(&pool->lock);
        WakeAllConditionVariable(&pool->timer_changed);
        WaitForSingleObject(pool->timer_thread, INFINITE);
        CloseHandle(pool->timer_thread);
        free(pool->queue);
        free(pool->timers);
        free(pool);
        return NULL;
    }
    return pool;
}

void spot_thread_pool_destroy(spot_thread_pool* pool) {
    size_t i;

    if (pool == NULL) {
        return;
    }

    AcquireSRWLockExclusive(&pool->lock);
    pool->shutting_down = 1;
    ReleaseSRWLockExclusive(&pool->lock);
    WakeAllConditionVariable(&pool->work_available);
    WakeAllConditionVariable(&pool->timer_changed);

    WaitForSingleObject(pool->timer_thread, INFINITE);
    CloseHandle(pool->timer_thread);
    for (i = 0; i < pool->thread_count; ++i) {
        WaitForSingleObject(pool->threads[i], INFINITE);
        CloseHandle(pool->threads[i]);
    }

    /* 队列里未执行的任务：释放任务引用，并释放其尚未触发的定时器引用。 */
    for (i = 0; i < pool->pending; ++i) {
        size_t index = (pool->head + i) % pool->capacity;
        spot_cancel_source_release(pool->queue[index].cancel);
    }
    for (i = 0; i < pool->timer_capacity; ++i) {
        if (pool->timers[i].active) {
            spot_cancel_source_release(pool->timers[i].cancel);
        }
    }

    free(pool->timers);
    free(pool->queue);
    free(pool);
}

spot_status spot_thread_pool_submit_with_timeout(spot_thread_pool* pool, spot_task_fn fn, void* user,
                                                 spot_cancel_source* cancel, uint32_t timeout_ms) {
    size_t index;
    size_t timer_index = (size_t)-1;
    uint64_t seq;
    ULONGLONG deadline;
    spot_cancel_source* effective = cancel;

    if (pool == NULL || fn == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    deadline = timeout_ms == 0 ? 0 : GetTickCount64() + (ULONGLONG)timeout_ms;
    if (deadline != 0 && effective == NULL) {
        effective = spot_cancel_source_create();
        if (effective == NULL) {
            return SPOT_ERR_OUT_OF_MEMORY;
        }
        /* create() 的初始引用归任务。 */
    } else if (effective != NULL) {
        spot_cancel_source_retain(effective);
    }

    AcquireSRWLockExclusive(&pool->lock);
    if (pool->shutting_down) {
        ReleaseSRWLockExclusive(&pool->lock);
        spot_cancel_source_release(effective);
        return SPOT_ERR_CANCELLED;
    }
    if (pool->pending == pool->capacity) {
        ReleaseSRWLockExclusive(&pool->lock);
        spot_cancel_source_release(effective);
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }
    if (deadline != 0) {
        size_t i;
        for (i = 0; i < pool->timer_capacity; ++i) {
            if (!pool->timers[i].active) {
                timer_index = i;
                break;
            }
        }
        if (timer_index == (size_t)-1) {
            ReleaseSRWLockExclusive(&pool->lock);
            spot_cancel_source_release(effective);
            return SPOT_ERR_BUFFER_TOO_SMALL;
        }
        spot_cancel_source_retain(effective); /* 定时器条目引用 */
    }

    seq = ++pool->next_seq;
    index = (pool->head + pool->pending) % pool->capacity;
    pool->queue[index].fn = fn;
    pool->queue[index].user = user;
    pool->queue[index].cancel = effective;
    pool->queue[index].seq = seq;
    pool->queue[index].deadline_ms = deadline;
    pool->queue[index].cancelled = 0;
    if (deadline != 0) {
        pool->timers[timer_index].cancel = effective;
        pool->timers[timer_index].deadline_ms = deadline;
        pool->timers[timer_index].seq = seq;
        pool->timers[timer_index].active = 1;
    }
    ++pool->pending;
    ReleaseSRWLockExclusive(&pool->lock);

    WakeAllConditionVariable(&pool->work_available);
    if (deadline != 0) {
        WakeAllConditionVariable(&pool->timer_changed);
    }
    return SPOT_OK;
}

spot_status spot_thread_pool_submit(spot_thread_pool* pool, spot_task_fn fn, void* user, spot_cancel_source* cancel) {
    return spot_thread_pool_submit_with_timeout(pool, fn, user, cancel, 0);
}

size_t spot_thread_pool_pending(const spot_thread_pool* pool) {
    size_t pending;

    if (pool == NULL) {
        return 0;
    }
    AcquireSRWLockExclusive((SRWLOCK*)&pool->lock);
    pending = pool->pending;
    ReleaseSRWLockExclusive((SRWLOCK*)&pool->lock);
    return pending;
}

void spot_thread_pool_cancel_pending(spot_thread_pool* pool) {
    size_t i;

    if (pool == NULL) {
        return;
    }

    AcquireSRWLockExclusive(&pool->lock);
    for (i = 0; i < pool->pending; ++i) {
        size_t index = (pool->head + i) % pool->capacity;
        pool->queue[index].cancelled = 1;
    }
    ReleaseSRWLockExclusive(&pool->lock);
}
