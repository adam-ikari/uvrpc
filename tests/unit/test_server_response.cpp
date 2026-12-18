/*
 * uvrpc_response_send() -- the documented way for a handler to answer a call.
 *
 * Until this file it had no test at all: its only callers are examples, and a
 * smoke run of an example proves it did not crash, not that the caller got
 * back the bytes the handler sent. The deprecated void wrapper
 * uvrpc_request_send_response() has coverage in test_boundary_values; this
 * pins the API that replaced it, including the msgid the client matches the
 * answer against.
 */

#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "uvrpc.h"

#include "../free_port.h"

namespace {

const uint8_t kReply[] = {'r', 'e', 's', 'p', 'o', 'n', 's', 'e'};

struct HandlerState {
    int calls = 0;
    int send_result = -1;
};

void reply_with_response_send(uvrpc_request_t* req, void* ctx) {
    auto* state = static_cast<HandlerState*>(ctx);
    state->calls++;
    state->send_result = uvrpc_response_send(req, kReply, sizeof(kReply));
}

struct ConnectState {
    int status = -1;
};

void record_connect(int status, void* ctx) {
    static_cast<ConnectState*>(ctx)->status = status;
}

struct ClientState {
    int calls = 0;
    int status = -1;
    size_t result_size = 0;
    uint8_t result[sizeof(kReply)] = {0};
};

void capture_response(uvrpc_response_t* resp, void* ctx) {
    auto* state = static_cast<ClientState*>(ctx);
    state->calls++;
    state->status = resp ? resp->status : -1;
    state->result_size = resp ? resp->result_size : 0;
    if (resp && resp->result && resp->result_size <= sizeof(state->result)) {
        memcpy(state->result, resp->result, resp->result_size);
    }
    uvrpc_response_free(resp);
}

/* UV_RUN_NOWAIT, not UV_RUN_ONCE: once the traffic is gone the loop has active
 * handles with nothing to do, and UV_RUN_ONCE would block forever -- turning a
 * failed expectation into a hung test binary. The budget is wall clock, so a
 * slow machine does not decide the result. */
template <typename Pred>
void pump_until(uv_loop_t* loop, Pred done, int budget_ms) {
    for (int elapsed = 0; elapsed < budget_ms && !done(); elapsed++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(1000);
    }
}

}  // namespace

TEST(UVRPCResponseSendTest, DeliversTheHandlersPayloadAndCountsTheResponse) {
    uv_loop_t loop;
    ASSERT_EQ(uv_loop_init(&loop), 0);

    int port = acceptance_free_port();
    ASSERT_GT(port, 0);
    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);

    uvrpc_config_t* server_config = uvrpc_config_new();
    uvrpc_config_set_loop(server_config, &loop);
    uvrpc_config_set_address(server_config, address);
    uvrpc_server_t* server = uvrpc_server_create(server_config);
    ASSERT_NE(server, nullptr);

    HandlerState handler_state;
    ASSERT_EQ(uvrpc_server_register(server, "echo", reply_with_response_send,
                                   &handler_state),
              UVRPC_OK);
    ASSERT_EQ(uvrpc_server_start(server), UVRPC_OK);

    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, address);
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    ASSERT_NE(client, nullptr);

    ConnectState connect_state;
    ASSERT_EQ(uvrpc_client_connect_with_callback(client, record_connect,
                                                 &connect_state),
              UVRPC_OK);
    pump_until(&loop, [&] { return connect_state.status != -1; }, 3000);
    ASSERT_EQ(connect_state.status, 0);

    ClientState client_state;
    ASSERT_EQ(uvrpc_client_call(client, "echo", nullptr, 0, capture_response,
                                &client_state),
              UVRPC_OK);
    pump_until(&loop, [&] { return client_state.calls > 0; }, 3000);

    EXPECT_EQ(handler_state.calls, 1);
    EXPECT_EQ(handler_state.send_result, UVRPC_OK);
    ASSERT_EQ(client_state.calls, 1);
    EXPECT_EQ(client_state.status, UVRPC_OK);
    EXPECT_EQ(client_state.result_size, sizeof(kReply));
    EXPECT_EQ(0, memcmp(client_state.result, kReply, sizeof(kReply)));
    /* Both counters, not just the response one: total_requests is incremented
     * in dispatch, before the handler runs, and nothing else in the suite
     * asserts it against real traffic -- a deleted increment stayed green. */
    EXPECT_EQ(uvrpc_server_get_total_requests(server), 1u);
    EXPECT_EQ(uvrpc_server_get_total_responses(server), 1u);

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    uvrpc_config_free(client_config);
    uvrpc_config_free(server_config);
    uv_run(&loop, UV_RUN_DEFAULT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}

TEST(UVRPCResponseSendTest, RefusesARequestThatCannotBeAnswered) {
    EXPECT_EQ(uvrpc_response_send(nullptr, nullptr, 0),
              UVRPC_ERROR_INVALID_PARAM);

    uvrpc_request_t req;
    memset(&req, 0, sizeof(req));
    EXPECT_EQ(uvrpc_response_send(&req, nullptr, 0), UVRPC_ERROR_INVALID_PARAM);
}
