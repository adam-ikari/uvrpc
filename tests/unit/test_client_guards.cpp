/*
 * Guard table for uvrpc_client_t: what a client that was never connected
 * refuses, and in which order the checks run.
 */

#include <gtest/gtest.h>

#include <uv.h>

#include "uvrpc.h"

class UVRPCClientGuardTest : public ::testing::Test {
protected:
    uv_loop_t loop;
    uvrpc_client_t* client = nullptr;

    void SetUp() override {
        uv_loop_init(&loop);
        uvrpc_config_t* config = uvrpc_config_new();
        uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
        uvrpc_config_set_loop(config, &loop);
        client = uvrpc_client_create(config);
        uvrpc_config_free(config);
    }

    void TearDown() override {
        if (client) {
            uvrpc_client_free(client);
        }
        for (int i = 0; i < 10; i++) {
            uv_run(&loop, UV_RUN_DEFAULT);
        }
        uv_loop_close(&loop);
    }
};

/* Oneway and batch must refuse to send on a client that was never connected,
 * with NOT_CONNECTED rather than a transport error. The batch connection
 * check runs before the count check, so a zero-length batch on a disconnected
 * client reports NOT_CONNECTED too; a missing array is caught before either. */
TEST_F(UVRPCClientGuardTest, UnconnectedClientRefusesOnewayAndBatch) {
    ASSERT_NE(client, nullptr);
    uint8_t params[] = {1};

    EXPECT_EQ(uvrpc_client_call_oneway(client, "m", params, sizeof(params)),
              UVRPC_ERROR_NOT_CONNECTED);

    const char* methods[] = {"m"};
    const uint8_t* params_array[] = {params};
    size_t params_sizes[] = {sizeof(params)};
    uvrpc_callback_t callbacks[] = {nullptr};
    void* contexts[] = {nullptr};

    EXPECT_EQ(uvrpc_client_call_batch(client, methods, params_array, params_sizes,
                                      callbacks, contexts, 1),
              UVRPC_ERROR_NOT_CONNECTED);
    EXPECT_EQ(uvrpc_client_call_batch(client, methods, params_array, params_sizes,
                                      callbacks, contexts, 0),
              UVRPC_ERROR_NOT_CONNECTED);
    EXPECT_EQ(uvrpc_client_call_batch(client, nullptr, params_array, params_sizes,
                                      callbacks, contexts, 1),
              UVRPC_ERROR_INVALID_PARAM);
}
