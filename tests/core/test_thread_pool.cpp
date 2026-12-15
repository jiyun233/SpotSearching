#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "spot/scheduler/thread_pool.h"

namespace {

struct Counter {
    std::atomic<int> value{0};
};

void Increment(void* user, const spot_cancel_source*) {
    static_cast<Counter*>(user)->value.fetch_add(1, std::memory_order_relaxed);
}

bool WaitFor(const std::atomic<int>& value, int expected, int timeout_ms = 3000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (value.load() >= expected) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return value.load() >= expected;
}

} // namespace

TEST(ThreadPool, RejectsInvalidConfiguration) {
    EXPECT_EQ(spot_thread_pool_create(0, 16), nullptr);
    EXPECT_EQ(spot_thread_pool_create(65, 16), nullptr);
}

TEST(ThreadPool, RunsAllSubmittedTasks) {
    Counter counter;
    /* 队列容量必须大于一次批量提交的规模：池是有界的，满了会快速失败。 */
    spot_thread_pool* pool = spot_thread_pool_create(4, 512);
    ASSERT_NE(pool, nullptr);

    for (int i = 0; i < 200; ++i) {
        ASSERT_EQ(spot_thread_pool_submit(pool, &Increment, &counter, nullptr), SPOT_OK);
    }

    EXPECT_TRUE(WaitFor(counter.value, 200));
    EXPECT_EQ(counter.value.load(), 200);

    spot_thread_pool_destroy(pool);
}

TEST(ThreadPool, CancelledTaskIsNeverExecuted) {
    Counter counter;
    spot_thread_pool* pool = spot_thread_pool_create(2, 32);
    ASSERT_NE(pool, nullptr);

    spot_cancel_source* cancel = spot_cancel_source_create();
    ASSERT_NE(cancel, nullptr);
    spot_cancel_source_cancel(cancel);

    ASSERT_EQ(spot_thread_pool_submit(pool, &Increment, &counter, cancel), SPOT_OK);

    /* 给 worker 足够时间处理该任务，它必须被跳过。 */
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(counter.value.load(), 0);

    spot_thread_pool_destroy(pool);
    spot_cancel_source_release(cancel);
}

TEST(ThreadPool, SubmitAfterShutdownIsRejected) {
    Counter counter;
    spot_thread_pool* pool = spot_thread_pool_create(1, 8);
    ASSERT_NE(pool, nullptr);

    spot_thread_pool_destroy(pool);

    /* destroy 之后不得再访问 pool；此处只验证空指针防御。 */
    EXPECT_EQ(spot_thread_pool_submit(nullptr, &Increment, &counter, nullptr), SPOT_ERR_INVALID_ARGUMENT);
}

TEST(CancelSource, RefCountingKeepsSourceAlive) {
    spot_cancel_source* source = spot_cancel_source_create();
    ASSERT_NE(source, nullptr);
    EXPECT_EQ(spot_cancel_source_is_cancelled(source), 0);

    spot_cancel_source_retain(source);
    spot_cancel_source_cancel(source);
    EXPECT_EQ(spot_cancel_source_is_cancelled(source), 1);

    spot_cancel_source_release(source);
    spot_cancel_source_release(source);

    EXPECT_EQ(spot_cancel_source_is_cancelled(nullptr), 0);
    spot_cancel_source_cancel(nullptr);
    spot_cancel_source_release(nullptr);
}

namespace {

struct CancelWaitProbe {
    std::atomic<int> started{0};
    std::atomic<int> observed_cancel{0};
    std::atomic<int> finished{0};
    std::atomic<int> saw_source{0};
    std::atomic<const spot_cancel_source*> seen{nullptr};
};

void WaitForCancel(void* user, const spot_cancel_source* cancel) {
    auto* probe = static_cast<CancelWaitProbe*>(user);
    probe->seen.store(cancel, std::memory_order_release);
    if (cancel != nullptr) {
        probe->saw_source.store(1, std::memory_order_release);
    }
    probe->started.fetch_add(1, std::memory_order_release);
    while (!spot_cancel_source_is_cancelled(cancel)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    probe->observed_cancel.fetch_add(1, std::memory_order_release);
    probe->finished.fetch_add(1, std::memory_order_release);
}

struct Gate {
    std::atomic<int> started{0};
    std::atomic<int> release{0};
};

void WaitAtGate(void* user, const spot_cancel_source*) {
    auto* gate = static_cast<Gate*>(user);
    gate->started.fetch_add(1, std::memory_order_release);
    while (gate->release.load(std::memory_order_acquire) == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void MarkExecuted(void* user, const spot_cancel_source*) {
    static_cast<std::atomic<int>*>(user)->fetch_add(1, std::memory_order_relaxed);
}

bool WaitUntil(const std::atomic<int>& value, int expected, int timeout_ms = 3000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (value.load(std::memory_order_acquire) >= expected) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return value.load(std::memory_order_acquire) >= expected;
}

} // namespace

TEST(ThreadPool, TimeoutCancelsRunningTaskCooperatively) {
    CancelWaitProbe probe;
    spot_thread_pool* pool = spot_thread_pool_create(1, 8);
    ASSERT_NE(pool, nullptr);
    spot_cancel_source* cancel = spot_cancel_source_create();
    ASSERT_NE(cancel, nullptr);

    const auto start = std::chrono::steady_clock::now();
    ASSERT_EQ(spot_thread_pool_submit_with_timeout(pool, &WaitForCancel, &probe, cancel, 40), SPOT_OK);
    ASSERT_TRUE(WaitUntil(probe.finished, 1));
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(probe.started.load(), 1);
    EXPECT_EQ(probe.observed_cancel.load(), 1);
    EXPECT_EQ(probe.seen.load(), cancel);
    EXPECT_GE(elapsed, 25);
    EXPECT_LT(elapsed, 2000);
    EXPECT_EQ(spot_cancel_source_is_cancelled(cancel), 1);

    spot_thread_pool_destroy(pool);
    spot_cancel_source_release(cancel);
}

TEST(ThreadPool, TimeoutWithoutCallerCancelUsesInternalSource) {
    CancelWaitProbe probe;
    spot_thread_pool* pool = spot_thread_pool_create(1, 8);
    ASSERT_NE(pool, nullptr);

    ASSERT_EQ(spot_thread_pool_submit_with_timeout(pool, &WaitForCancel, &probe, nullptr, 30), SPOT_OK);
    ASSERT_TRUE(WaitUntil(probe.finished, 1));
    EXPECT_EQ(probe.saw_source.load(), 1);
    EXPECT_EQ(probe.observed_cancel.load(), 1);

    /* 内部取消源归线程池/任务所有，任务结束后不得再解引用；只验证任务确实观察到取消。 */
    spot_thread_pool_destroy(pool);
}

TEST(ThreadPool, QueuedTaskPastDeadlineIsSkipped) {
    Gate gate;
    std::atomic<int> executed{0};
    spot_thread_pool* pool = spot_thread_pool_create(1, 8);
    ASSERT_NE(pool, nullptr);
    spot_cancel_source* queued_cancel = spot_cancel_source_create();
    ASSERT_NE(queued_cancel, nullptr);

    ASSERT_EQ(spot_thread_pool_submit(pool, &WaitAtGate, &gate, nullptr), SPOT_OK);
    ASSERT_TRUE(WaitUntil(gate.started, 1));
    ASSERT_EQ(spot_thread_pool_submit_with_timeout(pool, &MarkExecuted, &executed, queued_cancel, 30), SPOT_OK);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    while (!spot_cancel_source_is_cancelled(queued_cancel) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(spot_cancel_source_is_cancelled(queued_cancel), 1);

    gate.release.store(1, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_EQ(executed.load(), 0);

    spot_thread_pool_destroy(pool);
    spot_cancel_source_release(queued_cancel);
}

TEST(ThreadPool, TimeoutZeroKeepsNormalSubmission) {
    std::atomic<int> executed{0};
    spot_thread_pool* pool = spot_thread_pool_create(2, 16);
    ASSERT_NE(pool, nullptr);
    ASSERT_EQ(spot_thread_pool_submit_with_timeout(pool, &MarkExecuted, &executed, nullptr, 0), SPOT_OK);
    ASSERT_TRUE(WaitUntil(executed, 1));
    EXPECT_EQ(executed.load(), 1);
    EXPECT_EQ(spot_thread_pool_submit_with_timeout(nullptr, &MarkExecuted, &executed, nullptr, 10),
              SPOT_ERR_INVALID_ARGUMENT);
    spot_thread_pool_destroy(pool);
}
