/**
 * UVRPC async primitives: promise, semaphore, waitgroup.
 *
 * This file exists because src/uvrpc_primitives.c had no test at all. It is
 * 1000 lines of public API -- exported from include/uvrpc_primitives.h,
 * documented with worked examples, exercised only by the demos in examples/ --
 * and the demos are not assertions. Four defects lived there, all of the kind
 * that a demo cannot catch because a demo is not asked to prove anything:
 *
 *  - uvrpc_promise_wait() returned UVRPC_OK for a promise that never settled,
 *    because a pending promise has no error code and 0 is UVRPC_OK. The
 *    documented call pattern then reads a result that does not exist.
 *  - uvrpc_promise_wait() used uv_run(UV_RUN_DEFAULT), which does not return
 *    while anything on the loop is referenced. A connected client is enough,
 *    so waiting for a response over TCP hung forever.
 *  - uvrpc_promise_get_result() left its out-parameters untouched on failure,
 *    and the documented example ignores its return value.
 *  - uvrpc_promise_race() freed its context from the first callback, so every
 *    loser that settled afterwards read freed memory.
 *
 * The loop-pumping helpers below use UV_RUN_ONCE for the reason the library
 * code now does: UV_RUN_DEFAULT only returns once nothing is referenced.
 */

#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "uvrpc.h"
#include "uvrpc_allocator.h"   /* uvrpc_free(), to give back combinator output */
#include "uvrpc_primitives.h"

#include "uvasync.h"
namespace {

/* Pump until `predicate` holds or we give up. Bounded on purpose: a test that
 * can wait forever is a way to burn CI minutes, not a test. */
template <typename Predicate>
bool PumpUntil(uv_loop_t* loop, Predicate predicate, int max_iterations = 200) {
    for (int i = 0; i < max_iterations; i++) {
        if (predicate()) return true;
        if (uv_run(loop, UV_RUN_ONCE) == 0) return predicate();
    }
    return predicate();
}

/* Resolves the promise after `delay_ms`, from the loop.
 *
 * The timer handle is closed inside its own callback, and uv_close() only
 * queues the close -- the handle memory has to stay valid until the loop runs
 * the close callback. A stack-allocated struct therefore has to outlive the
 * next loop iteration, which is why this is a fixture member rather than a
 * local: a local crashed the first time the test ran. */
struct DelayedResolve {
    uvrpc_promise_t* promise;
    uv_timer_t timer;
    const uint8_t* payload;
    size_t size;

    static void fire(uv_timer_t* t) {
        auto* self = static_cast<DelayedResolve*>(t->data);
        uvrpc_promise_resolve(self->promise, self->payload, self->size);
        uv_close((uv_handle_t*)&self->timer, nullptr);
    }
};

class Promises : public ::testing::Test {
protected:
    uv_loop_t loop;
    /* Fixture members, not locals: see DelayedResolve. The semaphore and the
     * waitgroup are here for the same reason -- their cleanup functions embed
     * a uv_async_t and close it, and that close is deferred to the next loop
     * iteration, by which time a local would be gone. */
    DelayedResolve delayed;
    uv_timer_t scratch;
    bool scratch_armed = false;
    uvrpc_semaphore_t semaphore;
    bool semaphore_armed = false;
    uvrpc_waitgroup_t waitgroup;
    bool waitgroup_armed = false;
    /* The promise the combinators fold into. Also a member: cleanup() closes
     * the embedded uv_async_t, and that close runs on a later iteration. */
    uvrpc_promise_t combined;
    bool combined_armed = false;

    void SetUp() override { uv_loop_init(&loop); }

    void TearDown() override {
        StopUnrelatedHandle();
        if (semaphore_armed) uvrpc_semaphore_cleanup(&semaphore);
        if (waitgroup_armed) uvrpc_waitgroup_cleanup(&waitgroup);
        if (combined_armed) uvrpc_promise_cleanup(&combined);
        /* Drain until the loop is quiet, so every handle closed above has
         * actually been closed before the fixture member it lives in goes
         * away. uv_close() only queues the work. */
        for (int i = 0; i < 20; i++) {
            if (uv_run(&loop, UV_RUN_ONCE) == 0) break;
        }
        /* Checked: a handle still open here is the leak this drain exists to
         * prevent, and uv_loop_close() is the only thing that notices it. */
        EXPECT_EQ(0, uv_loop_close(&loop));
    }

    void StartDelayedResolve(uvrpc_promise_t* promise,
                             const uint8_t* payload, size_t size,
                             int delay_ms) {
        delayed.promise = promise;
        delayed.payload = payload;
        delayed.size = size;
        uv_timer_init(&loop, &delayed.timer);
        delayed.timer.data = &delayed;
        uv_timer_start(&delayed.timer, DelayedResolve::fire, delay_ms, 0);
    }

    /* A handle on the loop that nothing else depends on, for asserting what a
     * wait does when it cannot be satisfied. Fixture member for the same
     * reason as DelayedResolve: uv_close() is deferred, so a local would be
     * dead memory by the time the loop ran the close. */
    void StartUnrelatedHandle(int delay_ms) {
        uv_timer_init(&loop, &scratch);
        scratch_armed = true;
        uv_timer_start(&scratch, [](uv_timer_t*) {}, delay_ms, 0);
    }

    void StopUnrelatedHandle() {
        if (scratch_armed) {
            uv_timer_stop(&scratch);
            uv_close((uv_handle_t*)&scratch, nullptr);
            scratch_armed = false;
        }
    }

    void InitSemaphore(int permits) {
        EXPECT_EQ(uvrpc_semaphore_init(&semaphore, &loop, permits), UVRPC_OK);
        semaphore_armed = true;
    }

    void InitWaitGroup() {
        EXPECT_EQ(uvrpc_waitgroup_init(&waitgroup, &loop), UVRPC_OK);
        waitgroup_armed = true;
    }

    void InitCombined() {
        EXPECT_EQ(uvrpc_promise_init(&combined, &loop), UVRPC_OK);
        combined_armed = true;
    }

    void FinishCombined() {
        if (combined_armed) {
            uvrpc_promise_cleanup(&combined);
            combined_armed = false;
        }
    }
};

}  // namespace

/* ---------------------------------------------------------------- wait() */

TEST_F(Promises, WaitOnPromiseThatNeverSettlesReportsFailure) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);

    EXPECT_EQ(uvrpc_promise_is_pending(promise), 1);

    /* Nothing on the loop can settle this, so wait() gives up. It must not
     * report success: UVRPC_OK is 0, and a pending promise's error_code is
     * also 0, so "return error_code" returns success for a promise that never
     * resolved. */
    const int ret = uvrpc_promise_wait(promise);
    EXPECT_NE(ret, UVRPC_OK) << "wait() reported success for an unsettled promise";
    EXPECT_EQ(ret, UVRPC_ERROR_TIMEOUT);
    EXPECT_EQ(uvrpc_promise_is_pending(promise), 1);

    uvrpc_promise_destroy(promise);
}

TEST_F(Promises, WaitReturnsResultOfAFulfilledPromise) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);

    const uint8_t payload[] = {1, 2, 3, 4};
    StartDelayedResolve(promise, payload, sizeof(payload), 10);

    EXPECT_EQ(uvrpc_promise_wait(promise), UVRPC_OK);
    EXPECT_EQ(uvrpc_promise_is_fulfilled(promise), 1);

    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(promise, &result, &size), UVRPC_OK);
    EXPECT_EQ(size, sizeof(payload));
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(memcmp(result, payload, sizeof(payload)), 0);

    uvrpc_promise_destroy(promise);
}

TEST_F(Promises, WaitReturnsTheRejectionCode) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);

    uvrpc_promise_reject(promise, UVRPC_ERROR_NOT_FOUND, "no such thing");

    EXPECT_EQ(uvrpc_promise_wait(promise), UVRPC_ERROR_NOT_FOUND);
    EXPECT_EQ(uvrpc_promise_is_rejected(promise), 1);
    EXPECT_STREQ(uvrpc_promise_get_error(promise), "no such thing");
    EXPECT_EQ(uvrpc_promise_get_error_code(promise), UVRPC_ERROR_NOT_FOUND);

    uvrpc_promise_destroy(promise);
}

TEST_F(Promises, WaitNeverReportsAZeroCodeRejectionAsSuccess) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);

    /* A rejection with code 0 is still a rejection. Returning the code as-is
     * made it indistinguishable from UVRPC_OK, so a caller went on to read a
     * result that was never produced. */
    ASSERT_EQ(uvrpc_promise_reject(promise, 0, "rejected without a code"),
              UVRPC_OK);

    EXPECT_EQ(uvrpc_promise_wait(promise), UVRPC_ERROR);
    EXPECT_EQ(uvrpc_promise_is_rejected(promise), 1);

    uvrpc_promise_destroy(promise);
}

TEST_F(Promises, WaitGivesUpWhenNothingCanSettleThePromise) {
    auto* promise = uvrpc_promise_create(&loop);

    /* A handle on the loop that the promise does not depend on -- the shape of
     * a connected client. Under UV_RUN_DEFAULT this is what made wait() hang:
     * DEFAULT returns only once nothing is referenced any more, so it never
     * got far enough to re-check the promise's state. The timer here is
     * one-shot and unrelated, so after it fires the loop has nothing left and
     * wait() has to give up rather than spin. */
    StartUnrelatedHandle(10);

    EXPECT_EQ(uvrpc_promise_wait(promise), UVRPC_ERROR_TIMEOUT);

    uvrpc_promise_destroy(promise);
}

/* --------------------------------------------------------- get_result() */

TEST_F(Promises, GetResultClearsOutputsWhenItFails) {
    auto* promise = uvrpc_promise_create(&loop);

    /* Poison the outputs the way an uninitialised stack would, then ask for a
     * result that does not exist. */
    uint8_t* result = reinterpret_cast<uint8_t*>(0xdeadbeef);
    size_t size = 12345;

    EXPECT_EQ(uvrpc_promise_get_result(promise, &result, &size),
              UVRPC_ERROR_INVALID_STATE);
    EXPECT_EQ(result, nullptr);
    EXPECT_EQ(size, 0u);

    uvrpc_promise_destroy(promise);
}

TEST_F(Promises, GetResultClearsOutputsForANullPromise) {
    uint8_t* result = reinterpret_cast<uint8_t*>(0xdeadbeef);
    size_t size = 12345;

    EXPECT_EQ(uvrpc_promise_get_result(nullptr, &result, &size),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(result, nullptr);
    EXPECT_EQ(size, 0u);
}

/* -------------------------------------------------------------- states */

TEST_F(Promises, StateTransitions) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);
    EXPECT_EQ(uvrpc_promise_is_pending(promise), 1);
    EXPECT_EQ(uvrpc_promise_is_fulfilled(promise), 0);
    EXPECT_EQ(uvrpc_promise_is_rejected(promise), 0);

    EXPECT_EQ(uvrpc_promise_resolve(promise, (const uint8_t*)"x", 1), UVRPC_OK);
    EXPECT_EQ(uvrpc_promise_is_fulfilled(promise), 1);
    EXPECT_EQ(uvrpc_promise_is_pending(promise), 0);

    /* Settling twice is a state error, not a silent overwrite. */
    EXPECT_EQ(uvrpc_promise_resolve(promise, (const uint8_t*)"y", 1),
              UVRPC_ERROR_INVALID_STATE);
    EXPECT_EQ(uvrpc_promise_reject(promise, -1, "late"),
              UVRPC_ERROR_INVALID_STATE);

    uvrpc_promise_destroy(promise);
}

TEST_F(Promises, NullArgumentsAreRejected) {
    uint8_t* result = nullptr;
    size_t size = 0;
    EXPECT_EQ(uvrpc_promise_resolve(nullptr, (const uint8_t*)"x", 1),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_reject(nullptr, -1, "x"), UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_wait(nullptr), UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_create(nullptr), nullptr);
    /* cleanup and destroy tolerate NULL */
    uvrpc_promise_cleanup(nullptr);
    uvrpc_promise_destroy(nullptr);
    EXPECT_EQ(uvrpc_promise_is_pending(nullptr), 0);
    EXPECT_EQ(uvrpc_promise_is_fulfilled(nullptr), 0);
    EXPECT_EQ(uvrpc_promise_is_rejected(nullptr), 0);
    EXPECT_EQ(uvrpc_promise_get_error(nullptr), nullptr);
    EXPECT_EQ(uvrpc_promise_get_error_code(nullptr), 0);
    EXPECT_EQ(uvrpc_promise_get_result(nullptr, &result, &size),
              UVRPC_ERROR_INVALID_PARAM);
}

/* ----------------------------------------------------------- combinators */

TEST_F(Promises, RaceForwardsTheFirstResultAndSurvivesTheRest) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a, b};
    ASSERT_EQ(uvrpc_promise_race(promises, 2, &combined, &loop), UVRPC_OK);

    uvrpc_promise_resolve(a, (const uint8_t*)"first", 5);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(&combined); }));
    EXPECT_EQ(uvrpc_promise_is_fulfilled(&combined), 1);

    /* The loser settles afterwards. Every raced promise was handed the same
     * context pointer, so freeing it from the first callback left this one
     * reading freed memory -- a use-after-free the ASan job would have caught
     * if anything had exercised race() at all.
     *
     * The loser's callback must be detached by the winning callback, so by the
     * time b settles nothing points at the freed context any more. Detaching
     * clears the data pointer; a surviving non-NULL one is exactly the old bug:
     * b would later call into a context that was already freed. Assert on it
     * directly, because reading freed memory under a normal build usually
     * looks like a pass. */
    EXPECT_EQ(b->callback_data, nullptr)
        << "race left a loser pointing at the context it freed";
    uvrpc_promise_resolve(b, (const uint8_t*)"second", 6);
    for (int i = 0; i < 10; i++) {
        if (uv_run(&loop, UV_RUN_ONCE) == 0) break;
    }
    EXPECT_EQ(uvrpc_promise_is_fulfilled(b), 1);

    /* The combined promise keeps the winner's bytes. */
    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);
    EXPECT_EQ(size, 5u);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(memcmp(result, "first", 5), 0);

    FinishCombined();
    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
}

/* An empty fulfilled payload is a valid race winner: it must be forwarded as
 * fulfilled with size 0, not rejected for lack of a copy buffer. */
TEST_F(Promises, RaceForwardsAnEmptyFulfilledPayload) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a};
    ASSERT_EQ(uvrpc_promise_race(promises, 1, &combined, &loop), UVRPC_OK);

    uvrpc_promise_resolve(a, (const uint8_t*)"", 0);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(&combined); }));
    EXPECT_EQ(uvrpc_promise_is_fulfilled(&combined), 1);

    uint8_t* result = nullptr;
    size_t size = 1;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);
    EXPECT_EQ(size, 0u);

    FinishCombined();
    uvrpc_promise_destroy(a);
}

TEST_F(Promises, AllCombinesEveryResult) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a, b};
    ASSERT_EQ(uvrpc_promise_all(promises, 2, &combined, &loop), UVRPC_OK);

    uvrpc_promise_resolve(a, (const uint8_t*)"aa", 2);
    uvrpc_promise_resolve(b, (const uint8_t*)"bbb", 3);

    EXPECT_EQ(uvrpc_promise_wait(&combined), UVRPC_OK);
    EXPECT_EQ(uvrpc_promise_is_fulfilled(&combined), 1);

    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);
    ASSERT_NE(result, nullptr);

    /* Layout, as uvrpc_promise_all() writes it: an int count, then per result
     * a size_t followed immediately by that result's bytes. Sizes are not
     * collected into a table. Results appear in completion order. */
    ASSERT_GE(size, sizeof(int));
    int count = 0;
    memcpy(&count, result, sizeof(count));
    EXPECT_EQ(count, 2);

    const uint8_t* cursor = result + sizeof(int);
    const uint8_t* const end = result + size;
    std::string joined;
    for (int i = 0; i < count && cursor + sizeof(size_t) <= end; i++) {
        size_t chunk = 0;
        memcpy(&chunk, cursor, sizeof(chunk));
        cursor += sizeof(chunk);
        ASSERT_LE(cursor + chunk, end);
        joined.append(reinterpret_cast<const char*>(cursor), chunk);
        cursor += chunk;
    }
    EXPECT_EQ(cursor, end) << "trailing bytes in the combined result";
    EXPECT_EQ(joined, "aabbb");

    FinishCombined();
    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
}

/* An empty fulfilled payload still contributes its size field to the packed
 * blob. There are no bytes to copy, and get_result legitimately hands back a
 * NULL buffer for them -- copying from it with a zero length is still a
 * memcpy() from NULL, which UBSan rejects. */
TEST_F(Promises, AllRecordsAnEmptyFulfilledPayload) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a};
    ASSERT_EQ(uvrpc_promise_all(promises, 1, &combined, &loop), UVRPC_OK);

    uvrpc_promise_resolve(a, (const uint8_t*)"", 0);
    EXPECT_EQ(uvrpc_promise_wait(&combined), UVRPC_OK);

    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);
    ASSERT_NE(result, nullptr);

    ASSERT_EQ(size, sizeof(int) + sizeof(size_t));
    int count = 0;
    memcpy(&count, result, sizeof(count));
    EXPECT_EQ(count, 1);
    size_t entry_size = 1;
    memcpy(&entry_size, result + sizeof(int), sizeof(entry_size));
    EXPECT_EQ(entry_size, 0u);

    FinishCombined();
    uvrpc_promise_destroy(a);
}

TEST_F(Promises, AllRejectsWhenAnyPromiseRejects) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a, b};
    ASSERT_EQ(uvrpc_promise_all(promises, 2, &combined, &loop), UVRPC_OK);

    uvrpc_promise_reject(a, UVRPC_ERROR_NOT_FOUND, "missing");
    /* The other one still has to report; the context has to outlive it. */
    uvrpc_promise_resolve(b, (const uint8_t*)"bb", 2);

    EXPECT_EQ(uvrpc_promise_wait(&combined), UVRPC_ERROR_NOT_FOUND);
    EXPECT_EQ(uvrpc_promise_is_rejected(&combined), 1);
    EXPECT_STREQ(uvrpc_promise_get_error(&combined), "missing");

    FinishCombined();
    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
}

/* Once all() is rejected the combined promise can never change again, so the
 * context must not wait for participants that may never report. Waiting is
 * what leaked it: a promise that never settles never runs its callback, and
 * the context was freed only by the last report. Detach first, then free --
 * nothing may still point at the context afterwards. */
TEST_F(Promises, AllDetachesRemainingParticipantsAfterRejection) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a, b};
    ASSERT_EQ(uvrpc_promise_all(promises, 2, &combined, &loop), UVRPC_OK);

    uvrpc_promise_callback_t all_callback = b->callback;

    uvrpc_promise_reject(a, UVRPC_ERROR_NOT_FOUND, "missing");
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_rejected(&combined); }));

    /* b never reported, yet the decision is already made. Its callback must be
     * detached from the context that was just freed: a surviving data pointer
     * is exactly the leak -- the context stays alive waiting for a promise
     * that may never settle -- and a surviving callback would later call into
     * freed memory. Assert directly, because both failure modes are silent in
     * a normal build. */
    EXPECT_EQ(b->callback_data, nullptr)
        << "all() left a participant pointing at the context it freed";
    EXPECT_NE(b->callback, all_callback)
        << "all() left the participant's callback in place";

    /* b settling afterwards must not reach the freed context. */
    uvrpc_promise_resolve(b, (const uint8_t*)"bb", 2);
    for (int i = 0; i < 10; i++) {
        if (uv_run(&loop, UV_RUN_ONCE) == 0) break;
    }
    EXPECT_EQ(uvrpc_promise_is_fulfilled(b), 1);

    FinishCombined();
    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
}

/* A combinator counts one completion per input slot, but a promise carries
 * only one callback: passing the same promise twice overwrites its own first
 * registration, so one slot can never report and the combined promise stays
 * pending forever. A NULL element cannot report at all. Both used to be
 * accepted (set_callback's refusal was ignored) and the wait hung; now the
 * input is refused up front. */
TEST_F(Promises, AllRefusesRepeatedAndNullParticipants) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    InitCombined();

    uvrpc_promise_t* repeated[] = {a, a};
    EXPECT_EQ(uvrpc_promise_all(repeated, 2, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);

    uvrpc_promise_t* with_null[] = {a, nullptr};
    EXPECT_EQ(uvrpc_promise_all(with_null, 2, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);

    FinishCombined();
    uvrpc_promise_destroy(a);
}

TEST_F(Promises, AllSettledRefusesRepeatedAndNullParticipants) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    InitCombined();

    uvrpc_promise_t* repeated[] = {a, a};
    EXPECT_EQ(uvrpc_promise_all_settled(repeated, 2, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);

    uvrpc_promise_t* with_null[] = {a, nullptr};
    EXPECT_EQ(uvrpc_promise_all_settled(with_null, 2, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);

    FinishCombined();
    uvrpc_promise_destroy(a);
}

/* The sync wrapper goes through the same duplicate check, and its failure
 * path (release combined, return) is a different one from the async case. */
TEST_F(Promises, AllSyncRefusesRepeatedParticipants) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);

    uvrpc_promise_t* repeated[2] = {a, a};
    uint8_t* result = nullptr;
    size_t size = 0;
    EXPECT_EQ(uvrpc_promise_all_sync(repeated, 2, &result, &size, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(result, nullptr);
    EXPECT_EQ(size, 0u);

    uvrpc_promise_destroy(a);
}

/* race shares the NULL problem with all/allSettled but not the duplicate one:
 * a NULL element can never report, so an array whose only entries are NULL
 * leaves the combined promise pending forever; a repeated promise is harmless
 * here because the first completion decides the race and the loser callbacks
 * are detached afterwards. */
TEST_F(Promises, RaceRefusesNullParticipants) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    InitCombined();

    uvrpc_promise_t* with_null[] = {a, nullptr};
    EXPECT_EQ(uvrpc_promise_race(with_null, 2, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);

    FinishCombined();
    uvrpc_promise_destroy(a);
}

TEST_F(Promises, AllSettledCompletesEvenWhenOneRejects) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a, b};
    ASSERT_EQ(uvrpc_promise_all_settled(promises, 2, &combined, &loop),
              UVRPC_OK);

    uvrpc_promise_resolve(a, (const uint8_t*)"ok", 2);
    uvrpc_promise_reject(b, UVRPC_ERROR_TIMEOUT, "too slow");

    EXPECT_EQ(uvrpc_promise_wait(&combined), UVRPC_OK);
    EXPECT_EQ(uvrpc_promise_is_fulfilled(&combined), 1);

    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);
    ASSERT_NE(result, nullptr);

    /* Layout: an int count, then per promise a status byte (1 fulfilled,
     * 2 rejected) followed by that promise's payload -- the bytes for a
     * fulfilled one, the int32 code and the NUL-terminated message for a
     * rejected one. */
    ASSERT_GE(size, sizeof(int) + 2);
    int count = 0;
    memcpy(&count, result, sizeof(count));
    EXPECT_EQ(count, 2);

    const uint8_t* cursor = result + sizeof(int);
    const uint8_t* const end = result + size;
    int fulfilled = 0;
    int rejected = 0;
    std::string reason;
    for (int i = 0; i < count && cursor < end; i++) {
        const uint8_t status = *cursor++;
        if (status == 1) {
            fulfilled++;
            ASSERT_LE(cursor + sizeof(size_t), end);
            size_t chunk = 0;
            memcpy(&chunk, cursor, sizeof(chunk));
            cursor += sizeof(chunk);
            ASSERT_LE(cursor + chunk, end);
            cursor += chunk;
        } else if (status == 2) {
            rejected++;
            ASSERT_LE(cursor + sizeof(int32_t), end);
            int32_t code = 0;
            memcpy(&code, cursor, sizeof(code));
            EXPECT_EQ(code, UVRPC_ERROR_TIMEOUT);
            cursor += sizeof(code);
            const char* message = reinterpret_cast<const char*>(cursor);
            size_t remaining = static_cast<size_t>(end - cursor);
            ASSERT_LT(strlen(message), remaining);
            reason = message;
            cursor += strlen(message) + 1;
        } else {
            ADD_FAILURE() << "unexpected status " << static_cast<int>(status);
            break;
        }
    }
    EXPECT_EQ(fulfilled, 1);
    EXPECT_EQ(rejected, 1);
    EXPECT_EQ(reason, "too slow");

    /* Exact packed layout, no padding: every field starts right after the
     * previous one, so a padding or reordering change fails here. */
    const size_t message_len = strlen("too slow") + 1;
    EXPECT_EQ(size,
              sizeof(int) + 1 + sizeof(size_t) + 2 + 1 + sizeof(int32_t) + message_len);

    EXPECT_EQ(result[sizeof(int)], 1) << "first entry is the fulfilled one";
    size_t first_size = 0;
    memcpy(&first_size, result + sizeof(int) + 1, sizeof(first_size));
    EXPECT_EQ(first_size, 2u);
    EXPECT_EQ(memcmp(result + sizeof(int) + 1 + sizeof(size_t), "ok", 2), 0);

    const uint8_t* second_status =
        result + sizeof(int) + 1 + sizeof(size_t) + 2;
    EXPECT_EQ(*second_status, 2) << "second entry is the rejected one";
    int32_t second_code = 0;
    memcpy(&second_code, second_status + 1, sizeof(second_code));
    EXPECT_EQ(second_code, UVRPC_ERROR_TIMEOUT);
    EXPECT_STREQ(reinterpret_cast<const char*>(second_status + 1 + sizeof(int32_t)),
                 "too slow");

    FinishCombined();
    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
}

/* A rejection whose message could not be attached (reject with NULL) must
 * still produce an entry the documented layout can walk to: status, code, then
 * a NUL-terminated (empty) message. Without the terminator a reader runs off
 * the end of the blob. */
TEST_F(Promises, AllSettledRejectedEntryWithoutAMessageStaysWellFormed) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    InitCombined();

    uvrpc_promise_t* promises[] = {a};
    ASSERT_EQ(uvrpc_promise_all_settled(promises, 1, &combined, &loop), UVRPC_OK);

    uvrpc_promise_reject(a, UVRPC_ERROR_TIMEOUT, nullptr);
    EXPECT_EQ(uvrpc_promise_wait(&combined), UVRPC_OK);

    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);
    ASSERT_NE(result, nullptr);

    /* int count, status 2, int32 code, one NUL byte. */
    EXPECT_EQ(size, sizeof(int) + 1 + sizeof(int32_t) + 1);
    ASSERT_GT(size, sizeof(int) + 1 + sizeof(int32_t));
    EXPECT_EQ(result[sizeof(int)], 2);
    int32_t code = 0;
    memcpy(&code, result + sizeof(int) + 1, sizeof(code));
    EXPECT_EQ(code, UVRPC_ERROR_TIMEOUT);
    EXPECT_EQ(result[size - 1], 0) << "the message is not NUL-terminated";

    FinishCombined();
    uvrpc_promise_destroy(a);
}

/* A fulfilled promise with an EMPTY payload: get_result succeeds with a
 * zero-size buffer. allSettled must record it as fulfilled with size 0 -- not
 * fall through to the "pending" status -- and the combined blob must still
 * carry the size_t field for it. UVRPC_MALLOC(0) may legitimately return NULL,
 * so the entry is written from the size, not from the pointer. */
TEST_F(Promises, AllSettledRecordsAnEmptyFulfilledPayload) {
    auto* a = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);

    InitCombined();

    uvrpc_promise_t* promises[] = {a};
    ASSERT_EQ(uvrpc_promise_all_settled(promises, 1, &combined, &loop),
              UVRPC_OK);

    uvrpc_promise_resolve(a, (const uint8_t*)"", 0);
    EXPECT_EQ(uvrpc_promise_wait(&combined), UVRPC_OK);

    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);
    ASSERT_NE(result, nullptr);

    ASSERT_EQ(size, sizeof(int) + 1 + sizeof(size_t));
    int count = 0;
    memcpy(&count, result, sizeof(count));
    EXPECT_EQ(count, 1);
    EXPECT_EQ(result[sizeof(int)], 1) << "empty payload is still fulfilled";
    size_t entry_size = 1;
    memcpy(&entry_size, result + sizeof(int) + 1, sizeof(entry_size));
    EXPECT_EQ(entry_size, 0u);

    FinishCombined();
    uvrpc_promise_destroy(a);
}

/* The combined result is a packed blob that callers walk by offset. This pins
 * the exact layout -- input order, no padding -- so a future change to the
 * writer cannot silently break every reader (the fields are unaligned by
 * construction, and consumers must memcpy them). */
TEST_F(Promises, AllLayoutIsPackedInInputOrder) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);

    InitCombined();

    /* b first in the array even though a was created first: the blob must
     * follow the array, not libuv's handle order. */
    uvrpc_promise_t* promises[] = {b, a};
    ASSERT_EQ(uvrpc_promise_all(promises, 2, &combined, &loop), UVRPC_OK);

    uvrpc_promise_resolve(a, (const uint8_t*)"aa", 2);
    uvrpc_promise_resolve(b, (const uint8_t*)"bbb", 3);
    EXPECT_EQ(uvrpc_promise_wait(&combined), UVRPC_OK);

    uint8_t* result = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(&combined, &result, &size), UVRPC_OK);

    const size_t expected = sizeof(int) + (sizeof(size_t) + 3) +
                            (sizeof(size_t) + 2);
    EXPECT_EQ(size, expected) << "no padding is allowed";

    int count = 0;
    memcpy(&count, result, sizeof(count));
    EXPECT_EQ(count, 2);

    size_t first = 0;
    memcpy(&first, result + sizeof(int), sizeof(first));
    EXPECT_EQ(first, 3u);
    EXPECT_EQ(memcmp(result + sizeof(int) + sizeof(size_t), "bbb", 3), 0);

    /* Deliberately unaligned: the second size_t starts right after "bbb".
     * A padding change would move it and fail here. */
    const uint8_t* second = result + sizeof(int) + sizeof(size_t) + 3;
    size_t second_size = 0;
    memcpy(&second_size, second, sizeof(second_size));
    EXPECT_EQ(second_size, 2u);
    EXPECT_EQ(memcmp(second + sizeof(size_t), "aa", 2), 0);

    FinishCombined();
    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
}

TEST_F(Promises, CombinatorsRejectBadArguments) {
    InitCombined();
    uvrpc_promise_t* promises[] = {nullptr};

    EXPECT_EQ(uvrpc_promise_all(nullptr, 1, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_all(promises, 0, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_all(promises, 1, nullptr, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_all(promises, 1, &combined, nullptr),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_race(nullptr, 1, &combined, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_all_settled(promises, 1, &combined, nullptr),
              UVRPC_ERROR_INVALID_PARAM);

    FinishCombined();
}

/* ------------------------------------------- the blocking combinators */

/* uvrpc_promise_all_sync() and uvrpc_promise_race_sync() kept their combined
 * promise in a local and then uvrpc_promise_cleanup()ed it. cleanup() queues a
 * uv_close(), and a queued close is not a completed one: libuv reads the handle
 * on the next loop turn, by which point the function has returned and its frame
 * is gone. Measured, over two already-resolved promises and a plain call:
 *
 *     all_sync -> UVRPC_OK
 *     uv_run() -> SIGSEGV
 *
 * What these assert is therefore not the return value but that the process is
 * still running and the loop still closes. The result layout is checked too,
 * because the blob these hand back has a format and no other test had ever
 * called them. */

/* Walk the combined blob uvrpc_promise_all() writes: an int count, then per
 * result a size_t followed immediately by that result's bytes. Returns the
 * concatenated bytes, or "" if the framing does not parse. */
static std::string UnpackCombined(const uint8_t* result, size_t size,
                                  int* out_count) {
    *out_count = -1;
    if (!result || size < sizeof(int)) return "";

    int count = 0;
    memcpy(&count, result, sizeof(count));
    *out_count = count;

    const uint8_t* cursor = result + sizeof(int);
    const uint8_t* const end = result + size;
    std::string joined;
    for (int i = 0; i < count && cursor + sizeof(size_t) <= end; i++) {
        size_t chunk = 0;
        memcpy(&chunk, cursor, sizeof(chunk));
        cursor += sizeof(chunk);
        if (cursor + chunk > end) return "";  /* framing runs past the end */
        joined.append(reinterpret_cast<const char*>(cursor), chunk);
        cursor += chunk;
    }
    if (cursor != end) return "";  /* trailing bytes: framing did not parse */
    return joined;
}

TEST_F(Promises, SyncAllCombinesResultsAndLeavesTheLoopUsable) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    uvrpc_promise_resolve(a, (const uint8_t*)"aa", 2);
    uvrpc_promise_resolve(b, (const uint8_t*)"bbb", 3);

    uvrpc_promise_t* promises[] = {a, b};
    uint8_t* result = nullptr;
    size_t size = 0;

    EXPECT_EQ(uvrpc_promise_all_sync(promises, 2, &result, &size, &loop),
              UVRPC_OK);

    /* The combined promise has been released by now. The loop still has its
     * close to run, and running it is exactly where the old stack-local frame
     * was read: this is the assertion that catches the defect. */
    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);
    SUCCEED() << "the loop still turned over after all_sync returned";

    int count = 0;
    if (result) {
        EXPECT_EQ(UnpackCombined(result, size, &count), "aabbb");
        EXPECT_EQ(count, 2);
        uvrpc_free(result);
    } else {
        FAIL() << "all_sync returned OK with no result";
    }

    /* Close the inputs so TearDown is not racing these. Note the loop is left
     * to TearDown: uvrpc_promise_wait() already drained it, and TearDown has to
     * be the one to run uv_loop_close(). */
    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);
}

/* Rejection reaches the caller as a failure rather than as an empty success. */
TEST_F(Promises, SyncAllReportsARejection) {
    auto* a = uvrpc_promise_create(&loop);
    auto* b = uvrpc_promise_create(&loop);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    uvrpc_promise_resolve(a, (const uint8_t*)"ok", 2);
    uvrpc_promise_reject(b, UVRPC_ERROR_NOT_FOUND, "no such thing");

    uvrpc_promise_t* promises[] = {a, b};
    uint8_t* result = reinterpret_cast<uint8_t*>(0x1);
    size_t size = 1;

    /* uvrpc_promise_wait() hands back the rejection's own code, and the
     * combinator forwards it -- not a generic "invalid state". */
    EXPECT_EQ(uvrpc_promise_all_sync(promises, 2, &result, &size, &loop),
              UVRPC_ERROR_NOT_FOUND);
    /* The out-parameters are not half-filled on the failure path. */
    EXPECT_EQ(result, reinterpret_cast<uint8_t*>(0x1));
    EXPECT_EQ(size, 1u);

    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);

    uvrpc_promise_destroy(a);
    uvrpc_promise_destroy(b);
    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);
}

TEST_F(Promises, SyncRaceTakesTheSettledPromise) {
    auto* settled = uvrpc_promise_create(&loop);
    auto* pending = uvrpc_promise_create(&loop);
    ASSERT_NE(settled, nullptr);
    ASSERT_NE(pending, nullptr);
    /* Resolved before the race is run, so this one is unambiguous -- the
     * alternative (two resolved promises) leaves the winner to whichever
     * callback the loop dispatches first, which is not worth asserting. */
    uvrpc_promise_resolve(settled, (const uint8_t*)"winner", 6);

    uvrpc_promise_t* promises[] = {pending, settled};
    uint8_t* result = nullptr;
    size_t size = 0;

    EXPECT_EQ(uvrpc_promise_race_sync(promises, 2, &result, &size, &loop),
              UVRPC_OK);

    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);

    ASSERT_NE(result, nullptr);
    EXPECT_EQ(size, 6u);
    if (result && size == 6) {
        EXPECT_EQ(memcmp(result, "winner", 6), 0);
    }
    uvrpc_free(result);
    uvrpc_promise_destroy(settled);

    /* The loser settles *after* race_sync() has already returned and released
     * the combined promise, which is the interesting case: the race context is
     * still alive and still holding a pointer to that combined promise. It
     * must be safe, because on_promise_race_callback() forwards to the combined
     * promise only from the first callback and this is not the first -- it
     * just counts down and frees the context. The context frees on this last
     * report, so leaving `pending` unresolved here would leak it. */
    uvrpc_promise_resolve(pending, (const uint8_t*)"late", 4);
    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);
    uvrpc_promise_destroy(pending);
    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);
}

TEST_F(Promises, SyncCombinatorsRejectBadArguments) {
    uint8_t* result = nullptr;
    size_t size = 0;
    uvrpc_promise_t* promises[] = {nullptr};

    EXPECT_EQ(uvrpc_promise_all_sync(nullptr, 1, &result, &size, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_all_sync(promises, 0, &result, &size, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_all_sync(promises, 1, &result, &size, nullptr),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_race_sync(nullptr, 1, &result, &size, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_race_sync(promises, 0, &result, &size, &loop),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_promise_race_sync(promises, 1, &result, &size, nullptr),
              UVRPC_ERROR_INVALID_PARAM);
}

/* then() and its alias set_callback() were never exercised: the callback
 * path (stored on the promise, scheduled by settlement, run from the loop
 * with the caller's user_data) had no test at all. */
TEST_F(Promises, ThenRunsTheCallbackOnceWithUserData) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);

    int calls = 0;
    auto count_call = [](uvrpc_promise_t*, void* user_data) {
        (*static_cast<int*>(user_data))++;
    };
    ASSERT_EQ(uvrpc_promise_then(promise, count_call, &calls), UVRPC_OK);

    uint8_t payload[] = {1, 2, 3};
    ASSERT_EQ(uvrpc_promise_resolve(promise, payload, sizeof(payload)), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return calls == 1; }));

    /* One settlement, one callback: later iterations must not repeat it. */
    for (int i = 0; i < 5; i++) uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(calls, 1);

    /* Attaching after settlement still schedules the callback. The pump is
     * NOWAIT on purpose: if the callback were scheduled but its handle never
     * unreferenced, UV_RUN_ONCE would block instead of failing the test. */
    int late_calls = 0;
    ASSERT_EQ(uvrpc_promise_then(promise, count_call, &late_calls), UVRPC_OK);
    for (int i = 0; i < 200 && late_calls == 0; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }
    EXPECT_EQ(late_calls, 1);
    EXPECT_EQ(calls, 1);

    uvrpc_promise_destroy(promise);
}

TEST_F(Promises, SetCallbackIsAnAliasForThen) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);

    int calls = 0;
    ASSERT_EQ(uvrpc_promise_set_callback(
                  promise,
                  [](uvrpc_promise_t*, void* user_data) {
                      (*static_cast<int*>(user_data))++;
                  },
                  &calls),
              UVRPC_OK);

    uint8_t payload[] = {0};
    ASSERT_EQ(uvrpc_promise_resolve(promise, payload, sizeof(payload)), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return calls == 1; }));

    uvrpc_promise_destroy(promise);
}

/* One callback slot: a second then() with a different callback used to
 * overwrite the first, which then never ran -- no error, no callback. */
TEST_F(Promises, ThenRefusesASecondCallback) {
    auto* promise = uvrpc_promise_create(&loop);
    ASSERT_NE(promise, nullptr);

    int first_calls = 0;
    int second_calls = 0;
    ASSERT_EQ(uvrpc_promise_then(promise,
                  [](uvrpc_promise_t*, void* d) { (*static_cast<int*>(d))++; },
                  &first_calls), UVRPC_OK);
    EXPECT_EQ(uvrpc_promise_then(promise,
                  [](uvrpc_promise_t*, void* d) { (*static_cast<int*>(d))++; },
                  &second_calls), UVRPC_ERROR_INVALID_STATE);

    uint8_t payload[] = {1};
    ASSERT_EQ(uvrpc_promise_resolve(promise, payload, sizeof(payload)), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return first_calls == 1; }))
        << "the first callback was lost";
    EXPECT_EQ(second_calls, 0) << "the refused callback ran";

    uvrpc_promise_destroy(promise);
}

/* ------------------------------------------------------------ semaphore */

TEST_F(Promises, SemaphoreHandsOutPermitsAndGivesThemBack) {
    InitSemaphore(1);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 1);

    auto* first = uvrpc_promise_create(&loop);
    auto* second = uvrpc_promise_create(&loop);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    /* First takes the only permit. */
    EXPECT_EQ(uvrpc_semaphore_acquire_async(&semaphore, first), UVRPC_OK);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 0);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(first); }));

    /* Second has to queue rather than resolve. */
    EXPECT_EQ(uvrpc_semaphore_acquire_async(&semaphore, second), UVRPC_OK);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 1);
    EXPECT_EQ(uvrpc_promise_is_pending(second), 1);

    /* Releasing hands the permit to the waiter, not back to the pool. */
    EXPECT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(second); }));
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 0);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 0);

    /* Now the permit is genuinely free. */
    EXPECT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 1);

    uvrpc_promise_destroy(first);
    uvrpc_promise_destroy(second);
    uvrpc_semaphore_cleanup(&semaphore);
    semaphore_armed = false;
}

/* One release, two waiters: the permit goes to the first waiter only. The
 * wake-up loop takes waiters while permits remain, so a release that woke both
 * (or decremented the permit per waiter without checking) would over-grant --
 * and the second promise would resolve without ever having a permit. */
TEST_F(Promises, SemaphoreWakesOneWaiterPerPermit) {
    InitSemaphore(1);
    auto* holder = uvrpc_promise_create(&loop);
    auto* first = uvrpc_promise_create(&loop);
    auto* second = uvrpc_promise_create(&loop);
    ASSERT_NE(holder, nullptr);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    EXPECT_EQ(uvrpc_semaphore_acquire_async(&semaphore, holder), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(holder); }));

    EXPECT_EQ(uvrpc_semaphore_acquire_async(&semaphore, first), UVRPC_OK);
    EXPECT_EQ(uvrpc_semaphore_acquire_async(&semaphore, second), UVRPC_OK);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 2);

    EXPECT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(first); }));
    EXPECT_EQ(uvrpc_promise_is_pending(second), 1)
        << "second waiter resolved without a permit";
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 1);

    EXPECT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(second); }));
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 0);

    uvrpc_promise_destroy(holder);
    uvrpc_promise_destroy(first);
    uvrpc_promise_destroy(second);
    uvrpc_semaphore_cleanup(&semaphore);
    semaphore_armed = false;
}

/* A wake references the async handle so the loop stays alive until the
 * callback that hands out the permit has run; the callback must drop that
 * reference, or a later uv_run(UV_RUN_DEFAULT) never returns. Two releases
 * before the loop runs are the harshest case -- libuv coalesces async sends,
 * so there is exactly one callback no matter how many wakes were requested.
 * Removing the callback's uv_unref() makes this test hang its drain loop. */
TEST_F(Promises, SemaphoreWakeDropsItsLoopReference) {
    InitSemaphore(0);
    auto* waiter = uvrpc_promise_create(&loop);
    ASSERT_NE(waiter, nullptr);

    ASSERT_EQ(uvrpc_semaphore_acquire_async(&semaphore, waiter), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 1);

    /* Two releases, no loop iteration in between: one coalesced callback. */
    ASSERT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);

    int iterations = 0;
    while (uv_run(&loop, UV_RUN_NOWAIT) != 0 && iterations < 10) {
        iterations++;
    }

    EXPECT_TRUE(uvrpc_promise_is_fulfilled(waiter));
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 0);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 1);
    EXPECT_LT(iterations, 10)
        << "loop never went quiet: a coalesced wake leaked a handle reference";

    uvrpc_promise_destroy(waiter);
    uvrpc_semaphore_cleanup(&semaphore);
    semaphore_armed = false;
}

/* set_permits() is the runtime-resize path and nothing in the tree calls it.
 * The header's contract: a negative value means more work is in flight than
 * the new limit allows, waiters stay queued until releases bring the count
 * back above zero, and a raise wakes as many waiters as the new permits
 * cover. */
TEST_F(Promises, SemaphoreSetPermitsResizesAndWakesWaiters) {
    InitSemaphore(0);
    auto* first = uvrpc_promise_create(&loop);
    auto* second = uvrpc_promise_create(&loop);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    ASSERT_EQ(uvrpc_semaphore_acquire_async(&semaphore, first), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_acquire_async(&semaphore, second), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 2);

    /* Lowering below zero is allowed, and zero permits wake nobody. */
    ASSERT_EQ(uvrpc_semaphore_set_permits(&semaphore, -2), UVRPC_OK);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), -2);
    uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(uvrpc_promise_is_pending(first), 1);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 2);

    /* Two releases climb back to zero: still no permit for a waiter. */
    ASSERT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 0);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 2);

    /* Raising above zero wakes exactly as many waiters as permits cover. */
    ASSERT_EQ(uvrpc_semaphore_set_permits(&semaphore, 1), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(first); }));
    EXPECT_EQ(uvrpc_promise_is_pending(second), 1);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 1);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 0);

    EXPECT_EQ(uvrpc_semaphore_set_permits(nullptr, 1), UVRPC_ERROR_INVALID_PARAM);

    uvrpc_promise_destroy(first);
    uvrpc_promise_destroy(second);
    uvrpc_semaphore_cleanup(&semaphore);
    semaphore_armed = false;
}

/* Several releases before the loop runs coalesce into ONE async callback
 * (libuv does not queue a send twice), and that callback is the only place a
 * waiter gets a permit. With permits clamped to the single callback, two
 * released permits handed out one: the second permit stayed in the pool while
 * the second waiter sat queued forever, even though both were free. The
 * callback must keep handing out waiters until either the queue or the pool
 * is empty, not do one round. */
TEST_F(Promises, SemaphoreCoalescedWakeHandsOutEveryReleasedPermit) {
    InitSemaphore(0);
    auto* first = uvrpc_promise_create(&loop);
    auto* second = uvrpc_promise_create(&loop);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    ASSERT_EQ(uvrpc_semaphore_acquire_async(&semaphore, first), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_acquire_async(&semaphore, second), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 2);

    /* Two releases, no loop iteration in between: one coalesced callback. */
    ASSERT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);

    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(second); }))
        << "the second released permit never reached its waiter";
    EXPECT_TRUE(uvrpc_promise_is_fulfilled(first));
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 0);
    EXPECT_EQ(uvrpc_semaphore_get_available(&semaphore), 0);

    uvrpc_promise_destroy(first);
    uvrpc_promise_destroy(second);
    uvrpc_semaphore_cleanup(&semaphore);
    semaphore_armed = false;
}

/* cancel_wait() removes exactly the named waiter and leaves its promise
 * alone: a caller that gave up owns the promise and decides when to release
 * it. Without this the semaphore keeps a pointer into memory the caller may
 * already have freed. */
TEST_F(Promises, SemaphoreCancelWaitDetachesOnlyTheNamedWaiter) {
    InitSemaphore(0);
    auto* first = uvrpc_promise_create(&loop);
    auto* second = uvrpc_promise_create(&loop);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    ASSERT_EQ(uvrpc_semaphore_acquire_async(&semaphore, first), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_acquire_async(&semaphore, second), UVRPC_OK);
    ASSERT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 2);

    EXPECT_EQ(uvrpc_semaphore_cancel_wait(&semaphore, first), UVRPC_OK);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 1);
    EXPECT_EQ(uvrpc_promise_is_pending(first), 1);

    /* Already detached: a second cancel finds nothing, and the other waiter
     * is untouched. */
    EXPECT_EQ(uvrpc_semaphore_cancel_wait(&semaphore, first),
              UVRPC_ERROR_NOT_FOUND);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(&semaphore), 1);

    EXPECT_EQ(uvrpc_semaphore_release(&semaphore), UVRPC_OK);
    EXPECT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(second); }));
    EXPECT_EQ(uvrpc_promise_is_pending(first), 1)
        << "the cancelled promise must not be resolved by a later permit";

    EXPECT_EQ(uvrpc_semaphore_cancel_wait(nullptr, first),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_semaphore_cancel_wait(&semaphore, nullptr),
              UVRPC_ERROR_INVALID_PARAM);

    uvrpc_promise_destroy(first);
    uvrpc_promise_destroy(second);
    uvrpc_semaphore_cleanup(&semaphore);
    semaphore_armed = false;
}

TEST_F(Promises, SemaphoreTryAcquireNeverBlocks) {
    InitSemaphore(2);

    EXPECT_EQ(uvrpc_semaphore_try_acquire(&semaphore), 1);
    EXPECT_EQ(uvrpc_semaphore_try_acquire(&semaphore), 1);
    EXPECT_EQ(uvrpc_semaphore_try_acquire(&semaphore), 0);
    EXPECT_EQ(uvrpc_semaphore_try_acquire(nullptr), 0);
    EXPECT_EQ(uvrpc_semaphore_get_available(nullptr), 0);
    EXPECT_EQ(uvrpc_semaphore_get_waiting_count(nullptr), 0);
    EXPECT_EQ(uvrpc_semaphore_release(nullptr), UVRPC_ERROR_INVALID_PARAM);

    uvrpc_semaphore_cleanup(&semaphore);
    semaphore_armed = false;
}

TEST_F(Promises, SemaphoreRejectsBadArguments) {
    auto* promise = uvrpc_promise_create(&loop);

    EXPECT_EQ(uvrpc_semaphore_init(nullptr, &loop, 1), UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_semaphore_init(&semaphore, nullptr, 1),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_semaphore_init(&semaphore, &loop, -1),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_semaphore_acquire_async(nullptr, promise),
              UVRPC_ERROR_INVALID_PARAM);

    InitSemaphore(1);
    EXPECT_EQ(uvrpc_semaphore_acquire_async(&semaphore, nullptr),
              UVRPC_ERROR_INVALID_PARAM);

    uvrpc_semaphore_cleanup(nullptr);
    uvrpc_promise_destroy(promise);
}

/* ------------------------------------------------------------- waitgroup */

TEST_F(Promises, WaitGroupCountsUpAndDown) {
    InitWaitGroup();
    EXPECT_EQ(uvrpc_get_count(&waitgroup), 0);

    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, 3), UVRPC_OK);
    EXPECT_EQ(uvrpc_get_count(&waitgroup), 3);
    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    EXPECT_EQ(uvrpc_get_count(&waitgroup), 2);

    /* A negative delta is how you subtract a batch. */
    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, -2), UVRPC_OK);
    EXPECT_EQ(uvrpc_get_count(&waitgroup), 0);

    EXPECT_EQ(uvrpc_waitgroup_add(nullptr, 1), UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_waitgroup_done(nullptr), UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_get_count(nullptr), 0);
    EXPECT_EQ(uvrpc_waitgroup_init(nullptr, &loop), UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_waitgroup_init(&waitgroup, nullptr),
              UVRPC_ERROR_INVALID_PARAM);

    uvrpc_waitgroup_cleanup(nullptr);
}

/* The completion promise. uvrpc_waitgroup_get_promise() resolved immediately
 * no matter what the count was, and uvrpc_waitgroup_done() never resolved
 * anything -- both were stubs, with the source saying so ("In a real
 * implementation, we would resolve the completion promise here").
 *
 * That breaks the usage the header itself documents:
 *
 *     uvrpc_waitgroup_add(&wg, 10);
 *     ... 10 async operations, each calling uvrpc_waitgroup_done(&wg) ...
 *     uvrpc_waitgroup_get_promise(&wg, p);
 *     uvrpc_promise_then(p, on_all_done, context);
 *
 * Here on_all_done fires while all ten are still outstanding, which is the one
 * thing a wait group exists to prevent. */
TEST_F(Promises, WaitGroupPromiseWaitsForTheCountToReachZero) {
    InitWaitGroup();
    /* Heap, not a local: uvrpc_promise_cleanup() closes a libuv handle and
     * that close is deferred, so the memory has to outlive the next loop
     * iteration. uvrpc_promise_create() is how the rest of this file does it. */
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    ASSERT_NE(p, nullptr);

    /* Three operations outstanding, then the promise is taken -- the order in
     * the header's example. It must be pending until the third done(). */
    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, 3), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_get_promise(&waitgroup, p), UVRPC_OK);
    EXPECT_TRUE(uvrpc_promise_is_pending(p)) << "resolved with 3 still to go";

    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    EXPECT_TRUE(uvrpc_promise_is_pending(p)) << "resolved with 2 still to go";

    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    EXPECT_TRUE(uvrpc_promise_is_pending(p)) << "resolved with 1 still to go";

    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    EXPECT_EQ(uvrpc_get_count(&waitgroup), 0);

    /* Resolving is not the same as the callback having run: uvrpc_promise_*
     * deliver through uv_async_send, so the loop has to turn over. */
    ASSERT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(p); }))
        << "the promise never resolved after the count reached zero";

    int32_t count_at_zero = -1;
    uint8_t* bytes = nullptr;
    size_t size = 0;
    ASSERT_EQ(uvrpc_promise_get_result(p, &bytes, &size), UVRPC_OK);
    EXPECT_EQ(size, sizeof(int32_t));
    if (bytes && size == sizeof(int32_t)) {
        memcpy(&count_at_zero, bytes, sizeof(int32_t));
    }
    EXPECT_EQ(count_at_zero, 0) << "the completion promise should report 0 left";

    uvrpc_promise_destroy(p);
}

/* The other order: a promise taken when nothing is outstanding resolves at
 * once, which is what the previous unconditional behaviour looked like -- and
 * is correct for an empty wait group. */
/* The promise is taken while work is outstanding; the next add() cycle starts
 * before that promise has fired. The promise belongs to the FIRST cycle: it must
 * settle when the first cycle's count reaches zero and must not be re-used for
 * the second one. add() only raises the count, so a second-cycle done() that
 * brings the count back to zero must not settle it again. */
TEST_F(Promises, WaitGroupPromiseBelongsToTheCycleThatTookIt) {
    InitWaitGroup();
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    ASSERT_NE(p, nullptr);

    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, 1), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_get_promise(&waitgroup, p), UVRPC_OK);
    EXPECT_TRUE(uvrpc_promise_is_pending(p));

    /* Second cycle begins before the first completes. */
    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, 1), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    EXPECT_TRUE(uvrpc_promise_is_pending(p))
        << "settled with the second cycle still outstanding";

    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    ASSERT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(p); }));

    uvrpc_promise_destroy(p);
}

TEST_F(Promises, WaitGroupPromiseResolvesAtOnceWhenNothingIsOutstanding) {
    InitWaitGroup();
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    ASSERT_NE(p, nullptr);

    EXPECT_EQ(uvrpc_waitgroup_get_promise(&waitgroup, p), UVRPC_OK);
    ASSERT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(p); }))
        << "an idle wait group never resolved its promise";

    uvrpc_promise_destroy(p);
}

/* A promise taken across a fresh add()/done() cycle must not be settled a
 * second time: the wait group detaches it once it has fired. Settling the same
 * promise twice would be UVRPC_ERROR_INVALID_STATE at best, and at worst the
 * caller's callback runs again for a completion it already handled. */
TEST_F(Promises, WaitGroupPromiseIsSettledOnlyOnce) {
    InitWaitGroup();
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    ASSERT_NE(p, nullptr);

    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, 1), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_get_promise(&waitgroup, p), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    ASSERT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(p); }));
    EXPECT_EQ(uvrpc_promise_get_error_code(p), 0);

    /* A second cycle. The old promise has fired and must stay exactly as it
     * was -- not re-resolved, not rejected. */
    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, 1), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_ONCE);

    EXPECT_TRUE(uvrpc_promise_is_fulfilled(p));
    EXPECT_FALSE(uvrpc_promise_is_rejected(p));

    uvrpc_promise_destroy(p);
}

TEST_F(Promises, WaitGroupPromiseRejectsBadArguments) {
    InitWaitGroup();
    uvrpc_promise_t* p = uvrpc_promise_create(&loop);
    ASSERT_NE(p, nullptr);

    EXPECT_EQ(uvrpc_waitgroup_get_promise(nullptr, p),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_waitgroup_get_promise(&waitgroup, nullptr),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_TRUE(uvrpc_promise_is_pending(p));

    uvrpc_promise_destroy(p);
}

/* One completion promise per wait group: a second get_promise() used to
 * overwrite the first, which was then never settled -- a caller waiting on it
 * hung with no error anywhere. */
TEST_F(Promises, WaitGroupRefusesASecondCompletionPromise) {
    InitWaitGroup();
    uvrpc_promise_t* first = uvrpc_promise_create(&loop);
    uvrpc_promise_t* second = uvrpc_promise_create(&loop);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    EXPECT_EQ(uvrpc_waitgroup_add(&waitgroup, 1), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_get_promise(&waitgroup, first), UVRPC_OK);
    EXPECT_EQ(uvrpc_waitgroup_get_promise(&waitgroup, second),
              UVRPC_ERROR_INVALID_STATE) << "the first promise would be lost";

    EXPECT_EQ(uvrpc_waitgroup_done(&waitgroup), UVRPC_OK);
    ASSERT_TRUE(PumpUntil(&loop, [&] { return uvrpc_promise_is_fulfilled(first); }))
        << "the first promise was detached and never settled";
    EXPECT_TRUE(uvrpc_promise_is_pending(second));

    uvrpc_promise_destroy(second);
    uvrpc_promise_destroy(first);
}
/* ---------------------------------------------------- scheduler lifetime */

/* uvasync_scheduler_create() has a failure path that closes the semaphore's
 * handle and returns NULL. The block that handle lives in is only freed by the
 * close callback, so the caller (uvasync_context_destroy) has to turn the loop
 * over before it tries uv_loop_close(): a still-open handle makes the close
 * fail with UV_EBUSY and the loop is freed with the handle inside it.
 *
 * The scheduler is destroyed and the loop drained here, which is the sequence
 * every real owner follows; valgrind is what judges whether the block came
 * back (see the acceptance note in uvasync.c). This asserts the observable
 * part: no pending handle is left behind after the drain. */
TEST_F(Promises, SchedulerDestroyLeavesNoPendingHandles) {
    uvasync_context_t* ctx = uvasync_context_create(&loop);
    ASSERT_NE(ctx, nullptr);
    uvasync_scheduler_t* sched = uvasync_scheduler_create(ctx, 2);
    ASSERT_NE(sched, nullptr);

    uvasync_scheduler_destroy(sched);
    /* Every queued close gets a turn; the block releases itself from the last
     * one. */
    for (int i = 0; i < 20; i++) {
        if (uv_run(&loop, UV_RUN_ONCE) == 0) break;
    }
    EXPECT_EQ(uv_loop_alive(&loop), 0) << "a handle stayed open after destroy";

    uvasync_context_destroy(ctx);
}
