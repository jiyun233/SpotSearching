#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "spot/scheduler/thread_pool.h"

namespace {

struct Counter {
    std::atomic<int> value{0};
};

void Increment(void *user, const spot_cancel_source *)
{
    static_cast<Counter *>(user)->value.fetch_add(1, std::memory_order_relaxed);
}

bool WaitFor(const std::atomic<int> &value, int expected, int timeout_ms = 3000)
{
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

TEST(ThreadPool, RejectsInvalidConfiguration)
{
    EXPECT_EQ(spot_thread_pool_create(0, 16), nullptr);
    EXPECT_EQ(spot_thread_pool_create(65, 16), nullptr);
}

TEST(ThreadPool, RunsAllSubmittedTasks)
{
    Counter counter;
    /* 队列容量必须大于一次批量提交的规模：池是有界的，满了会快速失败。 */
    spot_thread_pool *pool = spot_thread_pool_create(4, 512);
    ASSERT_NE(pool, nullptr);

    for (int i = 0; i < 200; ++i) {
        ASSERT_EQ(spot_thread_pool_submit(pool, &Increment, &counter, nullptr), SPOT_OK);
    }

    EXPECT_TRUE(WaitFor(counter.value, 200));
    EXPECT_EQ(counter.value.load(), 200);

    spot_thread_pool_destroy(pool);
}

TEST(ThreadPool, CancelledTaskIsNeverExecuted)
{
    Counter counter;
    spot_thread_pool *pool = spot_thread_pool_create(2, 32);
    ASSERT_NE(pool, nullptr);

    spot_cancel_source *cancel = spot_cancel_source_create();
    ASSERT_NE(cancel, nullptr);
    spot_cancel_source_cancel(cancel);

    ASSERT_EQ(spot_thread_pool_submit(pool, &Increment, &counter, cancel), SPOT_OK);

    /* 给 worker 足够时间处理该任务，它必须被跳过。 */
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(counter.value.load(), 0);

    spot_thread_pool_destroy(pool);
    spot_cancel_source_release(cancel);
}

TEST(ThreadPool, SubmitAfterShutdownIsRejected)
{
    Counter counter;
    spot_thread_pool *pool = spot_thread_pool_create(1, 8);
    ASSERT_NE(pool, nullptr);

    spot_thread_pool_destroy(pool);

    /* destroy 之后不得再访问 pool；此处只验证空指针防御。 */
    EXPECT_EQ(spot_thread_pool_submit(nullptr, &Increment, &counter, nullptr), SPOT_ERR_INVALID_ARGUMENT);
}

TEST(CancelSource, RefCountingKeepsSourceAlive)
{
    spot_cancel_source *source = spot_cancel_source_create();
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
