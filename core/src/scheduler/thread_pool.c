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
    void *user;
    spot_cancel_source *cancel;
    int cancelled;
} pool_task;

struct spot_thread_pool {
    HANDLE threads[SPOT_THREAD_POOL_MAX_THREADS];
    size_t thread_count;

    SRWLOCK lock;
    CONDITION_VARIABLE work_available;

    pool_task *queue;
    size_t capacity;
    size_t head;
    size_t pending;
    int shutting_down;
};

spot_cancel_source *spot_cancel_source_create(void)
{
    spot_cancel_source *source = (spot_cancel_source *)calloc(1, sizeof(spot_cancel_source));

    if (source != NULL) {
        source->refs = 1;
        source->cancelled = 0;
    }
    return source;
}

void spot_cancel_source_retain(spot_cancel_source *source)
{
    if (source == NULL) {
        return;
    }
    InterlockedIncrement(&source->refs);
}

void spot_cancel_source_release(spot_cancel_source *source)
{
    if (source == NULL) {
        return;
    }
    if (InterlockedDecrement(&source->refs) == 0) {
        free(source);
    }
}

void spot_cancel_source_cancel(spot_cancel_source *source)
{
    if (source == NULL) {
        return;
    }
    InterlockedExchange(&source->cancelled, 1);
}

int spot_cancel_source_is_cancelled(const spot_cancel_source *source)
{
    if (source == NULL) {
        return 0;
    }
    /* LONG 在 x86/x64 上的对齐读取是原子的，这里只需要最终一致。 */
    return source->cancelled != 0;
}

static DWORD WINAPI worker_main(LPVOID parameter)
{
    spot_thread_pool *pool = (spot_thread_pool *)parameter;

    for (;;) {
        pool_task task;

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

        if (!task.cancelled && !spot_cancel_source_is_cancelled(task.cancel)) {
            task.fn(task.user, task.cancel);
        }
        spot_cancel_source_release(task.cancel);
    }
    return 0;
}

spot_thread_pool *spot_thread_pool_create(size_t thread_count, size_t queue_capacity)
{
    spot_thread_pool *pool;
    size_t i;

    if (thread_count == 0 || thread_count > SPOT_THREAD_POOL_MAX_THREADS) {
        return NULL;
    }

    pool = (spot_thread_pool *)calloc(1, sizeof(spot_thread_pool));
    if (pool == NULL) {
        return NULL;
    }

    pool->capacity = queue_capacity == 0 ? SPOT_THREAD_POOL_DEFAULT_QUEUE : queue_capacity;
    pool->queue = (pool_task *)calloc(pool->capacity, sizeof(pool_task));
    if (pool->queue == NULL) {
        free(pool);
        return NULL;
    }

    InitializeSRWLock(&pool->lock);
    InitializeConditionVariable(&pool->work_available);

    for (i = 0; i < thread_count; ++i) {
        HANDLE thread = CreateThread(NULL, 0, worker_main, pool, 0, NULL);
        if (thread == NULL) {
            break;
        }
        pool->threads[pool->thread_count] = thread;
        ++pool->thread_count;
    }

    if (pool->thread_count == 0) {
        free(pool->queue);
        free(pool);
        return NULL;
    }
    return pool;
}

void spot_thread_pool_destroy(spot_thread_pool *pool)
{
    size_t i;

    if (pool == NULL) {
        return;
    }

    AcquireSRWLockExclusive(&pool->lock);
    pool->shutting_down = 1;
    ReleaseSRWLockExclusive(&pool->lock);
    WakeAllConditionVariable(&pool->work_available);

    for (i = 0; i < pool->thread_count; ++i) {
        WaitForSingleObject(pool->threads[i], INFINITE);
        CloseHandle(pool->threads[i]);
    }

    /* 队列里未执行的任务需要释放其持久的取消源引用。 */
    for (i = 0; i < pool->pending; ++i) {
        size_t index = (pool->head + i) % pool->capacity;
        spot_cancel_source_release(pool->queue[index].cancel);
    }

    free(pool->queue);
    free(pool);
}

spot_status spot_thread_pool_submit(spot_thread_pool *pool,
                                    spot_task_fn fn,
                                    void *user,
                                    spot_cancel_source *cancel)
{
    size_t index;

    if (pool == NULL || fn == NULL) {
        return SPOT_ERR_INVALID_ARGUMENT;
    }

    AcquireSRWLockExclusive(&pool->lock);
    if (pool->shutting_down) {
        ReleaseSRWLockExclusive(&pool->lock);
        return SPOT_ERR_CANCELLED;
    }
    if (pool->pending == pool->capacity) {
        ReleaseSRWLockExclusive(&pool->lock);
        return SPOT_ERR_BUFFER_TOO_SMALL;
    }

    index = (pool->head + pool->pending) % pool->capacity;
    pool->queue[index].fn = fn;
    pool->queue[index].user = user;
    pool->queue[index].cancel = cancel;
    pool->queue[index].cancelled = 0;
    if (cancel != NULL) {
        spot_cancel_source_retain(cancel);
    }
    ++pool->pending;
    ReleaseSRWLockExclusive(&pool->lock);

    WakeAllConditionVariable(&pool->work_available);
    return SPOT_OK;
}

size_t spot_thread_pool_pending(const spot_thread_pool *pool)
{
    size_t pending;

    if (pool == NULL) {
        return 0;
    }
    AcquireSRWLockExclusive((SRWLOCK *)&pool->lock);
    pending = pool->pending;
    ReleaseSRWLockExclusive((SRWLOCK *)&pool->lock);
    return pending;
}

void spot_thread_pool_cancel_pending(spot_thread_pool *pool)
{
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
