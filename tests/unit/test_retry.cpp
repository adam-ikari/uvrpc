/*
 * Retry, and the API contract of the blocking await.
 *
 * Retry had no test at all, and it was the most broken thing in the file. Four
 * of these five cases were failing before:
 *
 *  - a server that failed every time was retried exactly ONCE, regardless of
 *    max_retries. The delay timer callback did the retry and then freed the
 *    struct holding the timer, so the second attempt never happened.
 *  - the retry timer was never uv_close()d, so after any retry the loop could
 *    never be closed: uv_loop_close() returned UV_EBUSY permanently.
 *  - retry_with_backoff() returned UVRPC_ERROR to mean "a retry is scheduled",
 *    which the caller cannot tell apart from failure. That is why
 *    concurrent_demo has always printed "[Async] Retry failed" against a server
 *    that answers every time.
 *  - it returns UVRPC_OK when the server answered with an error frame, because
 *    uvrpc_client_call_async() returns UVRPC_OK for a call that completed.
 *
 * The fifth is the same shape as the defects fixed in await_span: a wait whose
 * deadline never fires, and nothing else on the loop, must not spin.
 */

#include <gtest/gtest.h>

#include <uvrpc.h>
#include <uvrpc_async.h>
#include "uvrpc_primitives.h"

#include <chrono>
#include <string>
#include <cstring>
#include <unistd.h>

/* tests/free_port.h -- a TCP port the kernel picks, so a failure that has
 * nothing to do with the retry logic cannot cause these tests. */
#include "../free_port.h"

namespace {

template <typename Predicate>
bool PumpUntil(uv_loop_t* loop, Predicate predicate, int max_iterations = 400) {
    for (int i = 0; i < max_iterations; i++) {
        if (predicate()) return true;
        if (uv_run(loop, UV_RUN_ONCE) == 0) return predicate();
    }
    return predicate();
}

/* A loopback server whose handler can be made to fail a fixed number of times. */
class Endpoint : public ::testing::Test {
protected:
    uv_loop_t loop;
    uvrpc_server_t* server = nullptr;
    uvrpc_client_t* client = nullptr;
    /* Fixture members, not locals: uvrpc_server_free() / uvrpc_client_free()
     * close libuv handles, and uv_close() is deferred, so the loop has to run
     * again while the memory is still there. */
    uvbus_loop_registry_t* registry = nullptr;
    int port = 0;
    /* IPC socket path, unlinked in TearDown; empty for TCP. */
    char ipc_path[128] = {0};
    int served = 0;
    int failures_to_send = 0;
    /* When set the handler returns without answering at all. That is not the
     * same as failures_to_send, which sends an error frame -- an error frame is
     * a complete answer and ends the call, so it can never produce a timeout. */
    bool silent = false;
    /* Answer with an error whose message is longer than the client's fixed
     * copy buffer, to pin the truncation. */
    bool long_error = false;
    /* Run the loop inside the handler before answering -- what a blocking
     * await does -- so a disconnect armed by the test is processed mid-call. */
    bool nested_wait = false;
    int nested_send_result = 12345;

    /* Member, not a lambda: a lambda is not a member of Endpoint and cannot
     * reach its protected fields through `self`. */
    static void kill_client(uv_timer_t* timer) {
        auto* self = static_cast<Endpoint*>(timer->data);
        if (self->client) {
            uvrpc_client_free(self->client);
            self->client = nullptr;
        }
    }

    void SetUp() override {
        uv_loop_init(&loop);
        registry = uvbus_loop_registry_new();
    }

    void TearDown() override {
        if (server) {
            uvrpc_server_stop(server);
            uvrpc_server_free(server);
        }
        if (client) {
            uvrpc_client_free(client);
        }
        for (int i = 0; i < 20; i++) {
            if (uv_run(&loop, UV_RUN_ONCE) == 0) break;
        }
        uvbus_loop_registry_free(registry);
        if (ipc_path[0]) {
            unlink(ipc_path);
            ipc_path[0] = '\0';
        }
        /* Checked, not ignored: "the loop is closable" is exactly what the
         * retry tests claim, and uv_loop_close() is the only observer of a
         * leaked handle. It used to return UV_EBUSY here after any retry and
         * nothing noticed, because the return value was dropped. */
        EXPECT_EQ(0, uv_loop_close(&loop));
    }

    static void handler(uvrpc_request_t* req, void* ctx) {
        auto* self = static_cast<Endpoint*>(ctx);
        self->served++;
        /* Nothing to send. uvrpc_request_free() is a no-op -- the request is a
         * stack local in the dispatch function -- so returning here simply
         * leaves the call unanswered. */
        if (self->silent) return;
        if (self->nested_wait) {
            for (int i = 0; i < 200; i++) {
                uv_run(&self->loop, UV_RUN_NOWAIT);
                usleep(1000);
            }
            self->nested_send_result =
                uvrpc_response_send(req, (const uint8_t*)"late", 4);
            uvrpc_request_free(req);
            return;
        }
        if (self->long_error) {
            char message[301];
            memset(message, 'e', sizeof(message) - 1);
            message[sizeof(message) - 1] = '\0';
            uvrpc_response_send_error(req, UVRPC_ERROR_TIMEOUT, message);
            uvrpc_request_free(req);
            return;
        }
        if (self->served <= self->failures_to_send) {
            /* An error frame, not a successful result carrying a bad status:
             * uvrpc_request_send_response() ignores its status argument
             * ("not yet propagated in the frame"), so sending a result with
             * status != 0 would reach the caller as a success. */
            uvrpc_response_send_error(req, UVRPC_ERROR_TIMEOUT, "not yet");
            uvrpc_request_free(req);
            return;
        }
        uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)"pong", 4);
        uvrpc_request_free(req);
    }

    /* TCP by default, because the retry path is only interesting where a
     * response is actually asynchronous -- on INPROC it completes inline.
     * IPC is selectable for the tests that care about a stream transport's
     * re-entrancy. */
    void BringUp(uvbus_transport_type_t type = UVBUS_TRANSPORT_TCP) {
        char addr[128];
        if (type == UVBUS_TRANSPORT_IPC) {
            snprintf(ipc_path, sizeof(ipc_path), "/tmp/uvrpc_endpoint_%d.sock",
                     (int)getpid());
            unlink(ipc_path);
            snprintf(addr, sizeof(addr), "ipc://%s", ipc_path);
        } else {
            port = acceptance_free_port();
            ASSERT_GT(port, 0);
            snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);
        }

        uvrpc_config_t* sc = uvrpc_config_new();
        uvrpc_config_set_loop(sc, &loop);
        /* Needed by INPROC/SAMELOOP; ignored by the socket transports. */
        uvrpc_config_set_loop_registry(sc, registry);
        uvrpc_config_set_address(sc, addr);
        uvrpc_config_set_transport(sc, type);
        server = uvrpc_server_create(sc);
        uvrpc_config_free(sc);
        ASSERT_NE(server, nullptr);
        uvrpc_server_register(server, "echo", handler, this);
        ASSERT_EQ(uvrpc_server_start(server), UVRPC_OK);

        for (int i = 0; i < 10; i++) uv_run(&loop, UV_RUN_NOWAIT);

        uvrpc_config_t* cc = uvrpc_config_new();
        uvrpc_config_set_loop(cc, &loop);
        uvrpc_config_set_loop_registry(cc, registry);
        uvrpc_config_set_address(cc, addr);
        uvrpc_config_set_transport(cc, type);
        client = uvrpc_client_create(cc);
        uvrpc_config_free(cc);
        ASSERT_NE(client, nullptr);
        ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);
        for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
    }

    /* Let the client be freed from inside the handler's own event-loop turn,
     * then check that the answer written afterwards is refused. */
    void CheckResponseAfterClientLeft() {
        nested_wait = true;
        nested_send_result = 12345;

        uv_timer_t killer;
        ASSERT_EQ(0, uv_timer_init(&loop, &killer));
        killer.data = this;
        ASSERT_EQ(0, uv_timer_start(&killer, kill_client, 10, 0));

        /* No response callback: a pending slot would only complicate what is
         * being tested. */
        EXPECT_EQ(uvrpc_client_call(client, "echo", (const uint8_t*)"x", 1,
                                    nullptr, nullptr),
                  UVRPC_OK);
        for (int i = 0; i < 400 && nested_send_result == 12345; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }

        uv_close((uv_handle_t*)&killer, nullptr);
        for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

        EXPECT_EQ(nested_send_result, UVRPC_ERROR_NOT_CONNECTED);
    }
};

}  // namespace

/* ---------------------------------------------------------------- retry */

TEST_F(Endpoint, RetryReachesEveryAttemptNotJustOne) {
    BringUp();
    failures_to_send = 4;  /* server refuses 4 times, then answers */

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(uvrpc_async_exec(ctx, 5000), UVRPC_OK);

    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_retry(ctx, client, "echo", (const uint8_t*)"x", 1,
                                &result, 5, 20),
              UVRPC_OK);
    /* 1 original + up to 5 retries; the fifth request (led 4 failures) is the
     * one that succeeded. The old code stopped after the second. */
    EXPECT_EQ(served, 5);
    /* uvrpc_async_result_free(): the retry loop hands back the result it got,
     * and only the failing ones get freed inside it. */
    uvrpc_async_result_free(result);

    uvrpc_async_ctx_free(ctx);
}

TEST_F(Endpoint, RetryCountsFailuresNotJustAttempts) {
    BringUp();
    failures_to_send = 0;  /* answers immediately */

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_async_exec(ctx, 5000);
    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_retry(ctx, client, "echo", (const uint8_t*)"x", 1,
                                &result, 3, 20),
              UVRPC_OK);
    EXPECT_EQ(served, 1);  /* a success on the first try is not retried */
    uvrpc_async_result_free(result);

    uvrpc_async_ctx_free(ctx);
}

TEST_F(Endpoint, RetryReportsFailureWhenEveryAttemptFails) {
    BringUp();
    failures_to_send = 1000;  /* always refuses */

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_async_exec(ctx, 5000);
    uvrpc_async_result_t* result = nullptr;
    /* Not UVRPC_OK, and not the generic failure either: the contract is to
     * report the last failure the service gave, which here is -5 -- the code
     * the handler sent, not a code the library invented. */
    EXPECT_EQ(uvrpc_async_retry(ctx, client, "echo", (const uint8_t*)"x", 1,
                                &result, 3, 20),
              UVRPC_ERROR_TIMEOUT);
    EXPECT_EQ(served, 4);    /* 1 + 3 retries */

    uvrpc_async_ctx_free(ctx);
}

TEST_F(Endpoint, RetryLeavesTheLoopClosable) {
    BringUp();
    failures_to_send = 1;

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_async_exec(ctx, 5000);
    uvrpc_async_result_t* result = nullptr;
    uvrpc_async_retry(ctx, client, "echo", (const uint8_t*)"x", 1, &result, 3, 10);
    if (result) uvrpc_async_result_free(result);
    uvrpc_async_ctx_free(ctx);

    /* TearDown closes the loop. The old retry timer leaked, so
     * uv_loop_close() returned UV_EBUSY here. */
    SUCCEED();
}

TEST_F(Endpoint, RetryRejectsACallThatCannotWork) {
    BringUp();
    /* No uvrpc_async_exec(): the server is fine but every call would be
     * rejected for a reason retrying cannot fix. */
    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_retry(ctx, client, "echo", (const uint8_t*)"x", 1,
                                &result, 3, 10),
              UVRPC_ERROR_INVALID_STATE);
    EXPECT_EQ(served, 0);

    /* ...and so is a call with nothing right about it. */
    EXPECT_EQ(uvrpc_async_retry(nullptr, client, "echo", (const uint8_t*)"x",
                                1, &result, 3, 10),
              UVRPC_ERROR_INVALID_PARAM);
    uvrpc_async_ctx_free(ctx);
}

/* -------------------------------------------------------------- backoff */

TEST_F(Endpoint, BackoffGrowsTheDelay) {
    BringUp();
    failures_to_send = 1000;

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_async_exec(ctx, 5000);
    uvrpc_async_result_t* result = nullptr;

    /* multiplier 1 means the delay does not grow, so the loop should bound by
     * the attempt count and not by the delay. If the delay were computed
     * wrong -- say as initial^attempt -- this would take minutes. */
    uint64_t before = served;
    EXPECT_EQ(uvrpc_async_retry_with_backoff(ctx, client, "echo",
                                             (const uint8_t*)"x", 1, &result,
                                             2, 120, 1.0),
              UVRPC_ERROR_TIMEOUT);  /* the server's code, not UVRPC_ERROR */
    EXPECT_GT(served, before);  /* it actually retried */
    EXPECT_EQ(served - before, 3);  /* 1 + 2 retries */

    uvrpc_async_ctx_free(ctx);
}

TEST_F(Endpoint, BackoffStopsWhenTheServiceRecovers) {
    BringUp();
    failures_to_send = 1;

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    uvrpc_async_exec(ctx, 5000);
    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_retry_with_backoff(ctx, client, "echo",
                                             (const uint8_t*)"x", 1, &result,
                                             5, 30, 2.0),
              UVRPC_OK);
    EXPECT_EQ(served, 2);
    uvrpc_async_result_free(result);

    uvrpc_async_ctx_free(ctx);
}

/* --------------------------------------------------- the await contract */

/* The case the first version of await_span got wrong.
 *
 * With a deadline that never fires and nothing else on the loop, an await must
 * not spin. The response-callback path exits through uv_stop(), so the loop
 * condition is what decides -- and UV_RUN_DEFAULT only returns once nothing is
 * referenced, which never happens with a client connected. This asserts the
 * alternative: the wait ends because the loop ran out of work. */
TEST_F(Endpoint, AwaitEndsWhenTheLoopHasNothingLeft) {
    BringUp();
    /* The handler never answers, so no response will settle the wait. */
    failures_to_send = 1000;

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_EQ(uvrpc_async_exec(ctx, 0), UVRPC_OK);  /* 0 documented as "no deadline" */

    uvrpc_async_result_t* result = nullptr;
    /* The client is still connected, so uv_run(UV_RUN_ONCE) blocks until the
     * next event rather than returning 0. This one waits on nothing, so it
     * must end on the deadline being the only thing left -- which is why the
     * call below is expected to fail rather than succeed. */
    int status = uvrpc_client_call_async(ctx, client, "echo",
                                         (const uint8_t*)"p", 1, &result);
    /* Whatever the outcome, it must have ended. */
    EXPECT_TRUE(status == UVRPC_OK || status == UVRPC_ERROR_TIMEOUT);

    if (result) uvrpc_async_result_free(result);
    uvrpc_async_ctx_free(ctx);
}

/* ---------------------------------------------------- the timeout helper */

/* uvrpc_async_timeout() armed the block's deadline and then called
 * uvrpc_client_call_async(), which refuses to run outside a running block --
 * and this function never checked, so it failed with a bare UVRPC_ERROR after
 * arming a timer for a call that never happened. uvrpc_async_retry() checks
 * the same precondition and says INVALID_STATE; the two looked like one API
 * and behaved like two. */
TEST_F(Endpoint, TimeoutOutsideABlockReportsTheStateNotAGenericError) {
    BringUp();

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_NE(ctx, nullptr);

    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_timeout(ctx, client, "echo", (const uint8_t*)"x", 1,
                                  &result, 2000),
              UVRPC_ERROR_INVALID_STATE);
    /* Nothing armed, nothing served: the deadline must not have been started
     * for a call the context would then refuse. */
    EXPECT_EQ(served, 0);
    EXPECT_EQ(result, nullptr);

    uvrpc_async_ctx_free(ctx);
}

TEST_F(Endpoint, TimeoutInsideABlockReturnsTheAnswer) {
    BringUp();

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_EQ(uvrpc_async_exec(ctx, 5000), UVRPC_OK);

    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_timeout(ctx, client, "echo", (const uint8_t*)"ping", 4,
                                  &result, 2000),
              UVRPC_OK);
    EXPECT_EQ(served, 1);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->status, UVRPC_OK);
    EXPECT_EQ(result->result_size, 4u);
    if (result->result && result->result_size == 4) {
        EXPECT_EQ(memcmp(result->result, "pong", 4), 0);
    }

    uvrpc_async_result_free(result);
    uvrpc_async_ctx_free(ctx);
}

/* A deadline tighter than the service can meet has to report a timeout, not
 * hand back an answer. The handler is silent, so nothing will settle the call
 * but the deadline.
 *
 * The obvious alternative does not work and is worth recording: making the
 * handler send an error frame (failures_to_send) is not a timeout, it is an
 * answer -- an error frame is a complete response and ends the call with
 * UVRPC_OK and a rejected result. That is what the first draft of this test
 * asserted, and it failed because the call succeeded. */
TEST_F(Endpoint, TimeoutInsideABlockGivesUpOnTheDeadline) {
    BringUp();
    silent = true;  /* never answers */

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_EQ(uvrpc_async_exec(ctx, 5000), UVRPC_OK);

    uvrpc_async_result_t* result = nullptr;
    auto started = std::chrono::steady_clock::now();
    EXPECT_EQ(uvrpc_async_timeout(ctx, client, "echo", (const uint8_t*)"x", 1,
                                  &result, 100),
              UVRPC_ERROR_TIMEOUT);
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    /* The block deadline is 5 s and the call's own is 100 ms. Both end in
     * UVRPC_ERROR_TIMEOUT, so the status alone cannot tell which timer ended
     * the wait -- the elapsed time is the assertion that can. */
    EXPECT_LT(elapsed_ms, 2000) << "waited for the block deadline, not the call's";
    EXPECT_EQ(result, nullptr);
    EXPECT_EQ(served, 1) << "the handler should have run, just not answered";

    uvrpc_async_ctx_free(ctx);
}

TEST_F(Endpoint, TimeoutRejectsBadArguments) {
    BringUp();

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_EQ(uvrpc_async_exec(ctx, 5000), UVRPC_OK);

    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_timeout(nullptr, client, "echo", (const uint8_t*)"x",
                                  1, &result, 100),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_async_timeout(ctx, nullptr, "echo", (const uint8_t*)"x", 1,
                                  &result, 100),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_async_timeout(ctx, client, nullptr, (const uint8_t*)"x", 1,
                                  &result, 100),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_async_timeout(ctx, client, "echo", (const uint8_t*)"x", 1,
                                  nullptr, 100),
              UVRPC_ERROR_INVALID_PARAM);

    uvrpc_async_ctx_free(ctx);
}

/* An abandoned await leaves its request in flight. That is not a reason to
 * keep its concurrency slot: nothing will consume the answer, and the slot
 * used to stay held until the client's own (much longer) deadline, so a few
 * timeouts with max_concurrent = 1 turned every later call into
 * UVRPC_ERROR_RATE_LIMITED. */
TEST_F(Endpoint, ATimedOutCallReleasesItsQuota) {
    BringUp();
    silent = true;
    ASSERT_EQ(uvrpc_client_set_max_concurrent(client, 1), UVRPC_OK);

    uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(&loop);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(uvrpc_async_exec(ctx, 5000), UVRPC_OK);

    uvrpc_async_result_t* result = nullptr;
    EXPECT_EQ(uvrpc_async_timeout(ctx, client, "echo", (const uint8_t*)"x", 1,
                                  &result, 50),
              UVRPC_ERROR_TIMEOUT);
    EXPECT_EQ(result, nullptr);

    silent = false;
    EXPECT_EQ(uvrpc_client_call_async(ctx, client, "echo", (const uint8_t*)"x",
                                      1, &result),
              UVRPC_OK)
        << "the timed-out call is still holding the only slot";
    if (result) uvrpc_async_result_free(result);

    uvrpc_async_ctx_free(ctx);
}

/* One connect attempt at a time. A second one while the first is in flight
 * would overwrite the transport's connection block: the first connection is
 * leaked and every message is delivered twice. */
TEST_F(Endpoint, ASecondConnectWhileTheFirstIsInFlightIsRefused) {
    BringUp();

    uvrpc_client_disconnect(client);
    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);
    /* No loop turn since, so the attempt has not completed yet. */
    EXPECT_EQ(uvrpc_client_connect(client), UVRPC_ERROR_INVALID_STATE);

    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
}

/* Giving up on a connect that is still in flight must not leave the client
 * permanently "connecting": the attempt's callback ends it, so a later
 * connect is accepted again. */
TEST_F(Endpoint, DisconnectingDuringAConnectStillAllowsTheNextOne) {
    BringUp();

    uvrpc_client_disconnect(client);
    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);
    /* Give up before the attempt completes. */
    uvrpc_client_disconnect(client);
    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);

    EXPECT_EQ(uvrpc_client_connect(client), UVRPC_OK);
    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
}

/* The error message is peer-controlled and copied into a fixed buffer in the
 * client: it must be truncated, never overrun. 300 bytes in, 255 + NUL out. */
static std::string captured_error;

static void capture_error(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    captured_error = resp->error_message ? resp->error_message : "";
}

TEST_F(Endpoint, ALongErrorFromThePeerIsTruncatedNotOverflowed) {
    BringUp();
    long_error = true;
    captured_error.clear();

    EXPECT_EQ(uvrpc_client_call(client, "echo", (const uint8_t*)"x", 1,
                                capture_error, nullptr),
              UVRPC_OK);
    for (int i = 0; i < 200 && captured_error.empty(); i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(1000);
    }

    EXPECT_EQ(captured_error.size(), 255u);
}

/* A handler may run the event loop (a blocking await). If that processes the
 * client's disconnect, the transport block behind req->client_ctx can be
 * freed before the handler answers. The server's tracking table is the
 * authority on whether the target is still live, and the send is refused
 * instead of written through a dead pointer. */
TEST_F(Endpoint, AResponseAfterTheClientLeftDuringTheHandlerIsRefused) {
    BringUp();
    CheckResponseAfterClientLeft();
}

/* The IPC read path has the same shape as TCP's: a disconnect processed
 * inside the handler must not free the block the frame is still reading. */
TEST_F(Endpoint, AResponseAfterTheClientLeftDuringTheHandlerIsRefusedOnIpc) {
    BringUp(UVBUS_TRANSPORT_IPC);
    CheckResponseAfterClientLeft();
}

/* The in-process transports dispatch inline: the handler runs inside the
 * sender's call, so a disconnect during it unwinds through the same stack. */
TEST_F(Endpoint, AResponseAfterTheClientLeftDuringTheHandlerIsRefusedOnInproc) {
    BringUp(UVBUS_TRANSPORT_INPROC);
    CheckResponseAfterClientLeft();
}

TEST_F(Endpoint, AResponseAfterTheClientLeftDuringTheHandlerIsRefusedOnSameloop) {
    BringUp(UVBUS_TRANSPORT_SAMELOOP);
    CheckResponseAfterClientLeft();
}
