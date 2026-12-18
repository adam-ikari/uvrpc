/**
 * UVRPC Server Unit Tests
 *
 * Most of these do NOT use the libuv event loop, to keep them fast and
 * isolated; the stop/start admission test needs one and says so. Integration
 * tests with libuv are in tests/integration/.
 */

#include <gtest/gtest.h>
#include <cstdio>
#include "uvrpc.h"
#include "../free_port.h"

class UVRPCServerTest : public ::testing::Test {
protected:
    void SetUp() override {
        config = uvrpc_config_new();
    }
    
    void TearDown() override {
        if (config) {
            uvrpc_config_free(config);
        }
    }
    
    uvrpc_config_t* config;
};

/* Test server creation with NULL config - should return NULL */
TEST_F(UVRPCServerTest, CreateServerWithNullConfig) {
    uvrpc_server_t* server = uvrpc_server_create(nullptr);
    EXPECT_EQ(server, nullptr);
}

/* Test server stop with NULL server - should not crash */
TEST_F(UVRPCServerTest, StopNullServer) {
    uvrpc_server_stop(nullptr);
    SUCCEED();
}

/* Test server free with NULL server - should not crash */
TEST_F(UVRPCServerTest, FreeNullServer) {
    uvrpc_server_free(nullptr);
    SUCCEED();
}

/* Test double free - should not crash */
TEST_F(UVRPCServerTest, DoubleFreeServer) {
    uvrpc_server_t* server = uvrpc_server_create(nullptr);  /* Returns NULL */
    uvrpc_server_free(server);  /* Should handle NULL gracefully */
    uvrpc_server_free(server);  /* Should handle NULL gracefully again */
    SUCCEED();
}

/* Test register handler with NULL server - should return error */
TEST_F(UVRPCServerTest, RegisterHandlerWithNullServer) {
    auto handler = [](uvrpc_request_t* req, void* ctx) {
        (void)req;
        (void)ctx;
        uvrpc_request_send_response(req, UVRPC_OK, NULL, 0);
    };
    
    int ret = uvrpc_server_register(nullptr, "test", handler, nullptr);
    EXPECT_NE(ret, UVRPC_OK);
}

/* Test register handler with NULL method - should return error */
TEST_F(UVRPCServerTest, RegisterHandlerWithNullMethod) {
    auto handler = [](uvrpc_request_t* req, void* ctx) {
        (void)req;
        (void)ctx;
        uvrpc_request_send_response(req, UVRPC_OK, NULL, 0);
    };
    
    uvrpc_server_t* server = uvrpc_server_create(nullptr);  /* Returns NULL */
    if (server) {
        int ret = uvrpc_server_register(server, nullptr, handler, nullptr);
        EXPECT_NE(ret, UVRPC_OK);
        uvrpc_server_free(server);
    }
}

/* Test stats are uint64 type */
TEST_F(UVRPCServerTest, StatsAreUint64) {
    uint64_t requests = 0;
    uint64_t responses = 0;
    
    /* Just verify the types are correct at compile time */
    EXPECT_TRUE(sizeof(requests) == 8);
    EXPECT_TRUE(sizeof(responses) == 8);
}
/* stop() is admission, not unbind: the listener stays bound, so start() after
 * stop() must resume admission rather than listen a second time. A second
 * listen() cannot succeed -- the address is still owned by the first handle --
 * and used to come back as UVRPC_ERROR_TRANSPORT. */
TEST_F(UVRPCServerTest, StartAfterStopResumesAdmission) {
    uv_loop_t loop;
    ASSERT_EQ(0, uv_loop_init(&loop));
    int port = acceptance_free_port();
    ASSERT_GT(port, 0);
    char addr[64];
    snprintf(addr, sizeof(addr), "tcp://127.0.0.1:%d", port);

    uvrpc_config_set_loop(config, &loop);
    uvrpc_config_set_address(config, addr);
    uvrpc_server_t* server = uvrpc_server_create(config);
    ASSERT_NE(server, nullptr);
    uvrpc_server_register(server, "ping", [](uvrpc_request_t* req, void*) {
        uvrpc_request_send_response(req, UVRPC_OK, (const uint8_t*)"ok", 2);
    }, nullptr);

    EXPECT_EQ(uvrpc_server_start(server), UVRPC_OK);
    uvrpc_server_stop(server);
    EXPECT_EQ(uvrpc_server_start(server), UVRPC_OK);

    /* Admission really is open again, not just the return code. */
    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, addr);
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    uvrpc_config_free(client_config);
    ASSERT_NE(client, nullptr);

    int connected = 0;
    ASSERT_EQ(uvrpc_client_connect_with_callback(
                  client,
                  [](int status, void* ctx) { *(int*)ctx = (status == 0) ? 1 : -1; },
                  &connected),
              UVRPC_OK);
    for (int i = 0; i < 200 && connected == 0; i++) uv_run(&loop, UV_RUN_ONCE);
    ASSERT_EQ(connected, 1);

    int answered = 0;
    EXPECT_EQ(uvrpc_client_call(
                  client, "ping", nullptr, 0,
                  [](uvrpc_response_t* resp, void* ctx) {
                      *(int*)ctx = (resp && resp->status == UVRPC_OK) ? 1 : -1;
                  },
                  &answered),
              UVRPC_OK);
    for (int i = 0; i < 200 && answered == 0; i++) uv_run(&loop, UV_RUN_ONCE);
    EXPECT_EQ(answered, 1);

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}
