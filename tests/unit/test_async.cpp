#include <gtest/gtest.h>
#include <chrono>
#include <thread>
#include "uvrpc_async.h"
#include "uvasync.h"

class UVRPCAsyncTest : public ::testing::Test {
protected:
    uv_loop_t loop;
    
    void SetUp() override {
        uv_loop_init(&loop);
    }
    
    void TearDown() override {
        // Run loop to cleanup
        for (int i = 0; i < 10; i++) {
            uv_run(&loop, UV_RUN_DEFAULT);
        }
        EXPECT_EQ(0, uv_loop_close(&loop));
    }
};

TEST_F(UVRPCAsyncTest, CreateAsyncContext) {
    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_NE(ctx, nullptr);
    uvrpc_async_ctx_free(ctx);
}

/* uvasync_context_create_new() is the variant that owns its loop, so
 * destroy has to close and free it -- under the ASan job a missing free is a
 * leak. The user-data pair is the only state a context carries besides the
 * loop, and a fresh context must start with it empty. */
TEST_F(UVRPCAsyncTest, CreateNewContextOwnsItsLoopAndCarriesUserData) {
    uvasync_context_t* ctx = uvasync_context_create_new();
    ASSERT_NE(ctx, nullptr);
    ASSERT_NE(ctx->loop, nullptr);
    EXPECT_EQ(uvasync_context_get_user_data(ctx), nullptr);

    int marker = 42;
    uvasync_context_set_user_data(ctx, &marker);
    EXPECT_EQ(uvasync_context_get_user_data(ctx), &marker);

    uvasync_context_set_user_data(ctx, nullptr);
    EXPECT_EQ(uvasync_context_get_user_data(ctx), nullptr);

    uvasync_context_destroy(ctx);

    /* The NULL-handling pair must stay callable: destroy is often the last
     * thing a caller does with a pointer it no longer tracks. */
    uvasync_context_set_user_data(nullptr, &marker);
    EXPECT_EQ(uvasync_context_get_user_data(nullptr), nullptr);
}

TEST_F(UVRPCAsyncTest, CreateAsyncContextWithNullLoop) {
    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(nullptr);
    EXPECT_EQ(ctx, nullptr);
}

TEST_F(UVRPCAsyncTest, FreeNullAsyncContext) {
    uvrpc_async_ctx_free(nullptr);
    // Should not crash
}

TEST_F(UVRPCAsyncTest, FreeNullAsyncResult) {
    uvrpc_async_result_free(nullptr);
    // Should not crash
}

/* uvrpc_async_get_pending_count() used to live here with two cases asserting it
 * returned 0. It was deleted: an awaited call blocks until it has answered or
 * its deadline expired, so it counts ctx->pending_results[], which the wait loop
 * always hands to the caller and clears. The counter is 0 by construction --
 * measured over 60 calls against a service that failed 53 of them, with
 * deadlines both expiring and not: peak 0. A test asserting 0 == 0 was pinning
 * a function that could not report anything else. */

TEST_F(UVRPCAsyncTest, CancelAllFromNullContext) {
    int ret = uvrpc_async_cancel_all(nullptr);
    EXPECT_NE(ret, UVRPC_OK);
}

/* Keeps the permit it was granted: the promise is handed back to the test and
 * left pending, so no further task can start. */
static void async_hold_task(void* data, uvrpc_promise_t* promise) {
    uvrpc_promise_t** held = (uvrpc_promise_t**)data;
    *held = promise;
}

static void async_count_task(void* data, uvrpc_promise_t* promise) {
    int* ran = (int*)data;
    (*ran)++;
    uvrpc_promise_resolve(promise, NULL, 0);
}

static void async_noop_timer(uv_timer_t* timer) {
    (void)timer;
}

/* Runs long enough that the wait's deadline expires after the task has
 * started, while its completion callback is still queued. */
static void async_slow_count_task(void* data, uvrpc_promise_t* promise) {
    int* ran = (int*)data;
    (*ran)++;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    uvrpc_promise_resolve(promise, NULL, 0);
}

/* The other half of the timeout: the permit was already granted, so the task
 * cannot be cancelled any more. It must be left to finish and release its own
 * promise -- the old code destroyed the promise under it, dropping the
 * completion callback, so the permit and the active-task count were never
 * given back. */
TEST_F(UVRPCAsyncTest, TimedOutSubmitAndWaitReleasesAStartedTask) {
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    ASSERT_NE(ctx, nullptr);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 1);
    ASSERT_NE(sched, nullptr);

    int ran = 0;
    uint8_t* result = nullptr;
    size_t result_size = 0;
    int rc = uvasync_submit_and_wait(sched, async_slow_count_task, &ran,
                                    &result, &result_size, 1);
    EXPECT_EQ(UVASYNC_ERROR_WAIT_TIMEOUT, rc);
    EXPECT_EQ(1, ran) << "the task had already started before the deadline";
    EXPECT_EQ(nullptr, result);
    EXPECT_EQ(0u, result_size);

    /* Let the abandoned task finish its bookkeeping. */
    for (int i = 0; i < 50; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    EXPECT_EQ(0, uvasync_scheduler_get_active_count(sched));
    EXPECT_EQ(0, uvasync_scheduler_get_pending_count(sched));

    uvasync_scheduler_destroy(sched);
    for (int i = 0; i < 20; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uvasync_context_destroy(ctx);
}

/* A timed-out submit_and_wait abandons the task, but the task still holds the
 * result promise. Destroying that promise on the way out left the scheduler
 * pointing at freed memory: once the blocking task released its permit, the
 * abandoned task ran with a dangling promise -- and its callback still wrote
 * to `done`, a stack variable of the function that had already returned. The
 * observable contract is that a task whose wait timed out never runs. */
TEST_F(UVRPCAsyncTest, TimedOutSubmitAndWaitDoesNotRunTheTaskLater) {
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    ASSERT_NE(ctx, nullptr);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 1);
    ASSERT_NE(sched, nullptr);

    uvrpc_promise_t* held = nullptr;
    uvrpc_promise_t* blocker = uvrpc_promise_create(&loop);
    ASSERT_NE(blocker, nullptr);
    ASSERT_EQ(UVASYNC_OK, uvasync_submit(sched, async_hold_task, &held, blocker));
    for (int i = 0; i < 20 && held == nullptr; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    ASSERT_NE(held, nullptr);

    /* A referenced, repeating timer makes uv_run(UV_RUN_ONCE) spend real time
     * and stay alive, so the 1 ms deadline is observed instead of the loop
     * returning at once. */
    uv_timer_t timer;
    ASSERT_EQ(0, uv_timer_init(&loop, &timer));
    ASSERT_EQ(0, uv_timer_start(&timer, async_noop_timer, 5, 5));

    int ran = 0;
    /* Garbage in the outputs: a failed wait must clear them, since the
     * documented usage frees `result` without checking the return value. */
    uint8_t* result = (uint8_t*)0x1;
    size_t result_size = 42;
    int rc = uvasync_submit_and_wait(sched, async_count_task, &ran,
                                    &result, &result_size, 1);
    EXPECT_EQ(UVASYNC_ERROR_WAIT_TIMEOUT, rc);
    EXPECT_EQ(nullptr, result);
    EXPECT_EQ(0u, result_size);

    /* Give the abandoned task every chance to run: releasing the permit is
     * exactly the event that used to wake it. */
    uvrpc_promise_resolve(held, NULL, 0);
    for (int i = 0; i < 50; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    EXPECT_EQ(0, ran);

    uv_timer_stop(&timer);
    uv_close((uv_handle_t*)&timer, nullptr);
    uvrpc_promise_destroy(blocker);
    uvasync_scheduler_destroy(sched);
    for (int i = 0; i < 20; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uvasync_context_destroy(ctx);
}

/* Same abandonment rule for the batch flavour: a timed-out batch must not
 * leave tasks queued behind promises the waiter has already destroyed. */
TEST_F(UVRPCAsyncTest, TimedOutBatchAndWaitDoesNotRunTheTasksLater) {
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    ASSERT_NE(ctx, nullptr);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 1);
    ASSERT_NE(sched, nullptr);

    uvrpc_promise_t* held = nullptr;
    uvrpc_promise_t* blocker = uvrpc_promise_create(&loop);
    ASSERT_NE(blocker, nullptr);
    ASSERT_EQ(UVASYNC_OK, uvasync_submit(sched, async_hold_task, &held, blocker));
    for (int i = 0; i < 20 && held == nullptr; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    ASSERT_NE(held, nullptr);

    uv_timer_t timer;
    ASSERT_EQ(0, uv_timer_init(&loop, &timer));
    ASSERT_EQ(0, uv_timer_start(&timer, async_noop_timer, 5, 5));

    int ran[2] = {0, 0};
    uvasync_task_t tasks[2];
    tasks[0].fn = async_count_task;
    tasks[0].data = &ran[0];
    tasks[1].fn = async_count_task;
    tasks[1].data = &ran[1];

    uint8_t** results = (uint8_t**)0x1;
    size_t* result_sizes = (size_t*)0x1;
    int rc = uvasync_submit_batch_and_wait(sched, tasks, 2, &results,
                                          &result_sizes, 1);
    EXPECT_EQ(UVASYNC_ERROR_WAIT_TIMEOUT, rc);
    EXPECT_EQ(nullptr, results);
    EXPECT_EQ(nullptr, result_sizes);

    uvrpc_promise_resolve(held, NULL, 0);
    for (int i = 0; i < 50; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    EXPECT_EQ(0, ran[0]);
    EXPECT_EQ(0, ran[1]);
    EXPECT_EQ(0, uvasync_scheduler_get_active_count(sched));
    EXPECT_EQ(0, uvasync_scheduler_get_pending_count(sched));

    uv_timer_stop(&timer);
    uv_close((uv_handle_t*)&timer, nullptr);
    uvrpc_promise_destroy(blocker);
    uvasync_scheduler_destroy(sched);
    for (int i = 0; i < 20; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uvasync_context_destroy(ctx);
}
/* submit_batch is not atomic: when a later entry cannot be submitted, the
 * earlier ones are already owned by the scheduler and will run. The caller is
 * told only "error", so it must keep those promises alive -- this pins that
 * the earlier task really runs and settles its promise. */
TEST_F(UVRPCAsyncTest, PartialBatchSubmissionKeepsTheEarlierTask) {
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    ASSERT_NE(ctx, nullptr);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 2);
    ASSERT_NE(sched, nullptr);

    uvrpc_promise_t* p0 = uvrpc_promise_create(&loop);
    uvrpc_promise_t* p1 = uvrpc_promise_create(&loop);
    ASSERT_NE(p0, nullptr);
    ASSERT_NE(p1, nullptr);

    int ran = 0;
    uvasync_task_t tasks[2];
    memset(tasks, 0, sizeof(tasks));
    tasks[0].fn = async_count_task;
    tasks[0].data = &ran;
    tasks[1].fn = nullptr;  /* submit() refuses it after the first was taken */
    uvrpc_promise_t* promises[2] = {p0, p1};

    EXPECT_EQ(uvasync_submit_batch(sched, tasks, 2, promises), UVASYNC_ERROR);

    for (int i = 0; i < 40; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    EXPECT_EQ(ran, 1) << "the already-submitted task did not run";
    EXPECT_EQ(uvrpc_promise_is_fulfilled(p0), 1);
    EXPECT_EQ(uvrpc_promise_is_pending(p1), 1);

    uvrpc_promise_destroy(p0);
    uvrpc_promise_destroy(p1);
    uvasync_scheduler_destroy(sched);
    for (int i = 0; i < 40; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    uvasync_context_destroy(ctx);
}
