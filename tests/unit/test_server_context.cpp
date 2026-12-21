#include <gtest/gtest.h>
#include "uvbus.h"
#include "uvrpc.h"

class UVRPCServerContextTest : public ::testing::Test {
protected:
    uv_loop_t loop;
    uvrpc_config_t* config;
    uvrpc_server_t* server;
    
    void SetUp() override {
        uv_loop_init(&loop);
        config = uvrpc_config_new();
        uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
        uvrpc_config_set_loop(config, &loop);
        server = uvrpc_server_create(config);
    }
    
    void TearDown() override {
        if (server) {
            uvrpc_server_free(server);
        }
        if (config) {
            uvrpc_config_free(config);
        }
        for (int i = 0; i < 10; i++) {
            uv_run(&loop, UV_RUN_DEFAULT);
        }
        EXPECT_EQ(0, uv_loop_close(&loop));
    }
};

/* Two servers cannot share one address, and the failure has to be the
 * specific code, not a generic transport error: uvrpc_server_start maps
 * UVBUS_ERROR_ALREADY_EXISTS (which the in-process transports report for a
 * duplicate endpoint) to UVRPC_ERROR_ALREADY_EXISTS. The mapping had no test
 * -- the coverage build showed the case never taken. */
TEST_F(UVRPCServerContextTest, StartOnTakenInprocAddressReportsAlreadyExists) {
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    uvrpc_config_t* first_config = uvrpc_config_new();
    ASSERT_NE(first_config, nullptr);
    uvrpc_config_set_loop(first_config, &loop);
    uvrpc_config_set_loop_registry(first_config, registry);
    uvrpc_config_set_address(first_config, "inproc://server_start_twice");
    uvrpc_config_set_transport(first_config, UVBUS_TRANSPORT_INPROC);
    uvrpc_server_t* first = uvrpc_server_create(first_config);
    ASSERT_NE(first, nullptr);
    ASSERT_EQ(uvrpc_server_start(first), UVRPC_OK);

    uvrpc_config_t* second_config = uvrpc_config_new();
    ASSERT_NE(second_config, nullptr);
    uvrpc_config_set_loop(second_config, &loop);
    uvrpc_config_set_loop_registry(second_config, registry);
    uvrpc_config_set_address(second_config, "inproc://server_start_twice");
    uvrpc_config_set_transport(second_config, UVBUS_TRANSPORT_INPROC);
    uvrpc_server_t* second = uvrpc_server_create(second_config);
    ASSERT_NE(second, nullptr);

    EXPECT_EQ(uvrpc_server_start(second), UVRPC_ERROR_ALREADY_EXISTS);

    uvrpc_server_free(second);
    uvrpc_server_free(first);
    uvrpc_config_free(second_config);
    uvrpc_config_free(first_config);
    uvbus_loop_registry_free(registry);
}

TEST_F(UVRPCServerContextTest, SetContext) {
    void* data = malloc(100);
    uvrpc_context_t* ctx = uvrpc_context_new(data);
    
    uvrpc_server_set_context(server, ctx);
    uvrpc_context_t* retrieved = uvrpc_server_get_context(server);
    
    EXPECT_EQ(retrieved, ctx);
    EXPECT_EQ(uvrpc_context_get_data(retrieved), data);
    
    uvrpc_context_free(ctx);
    free(data);
}

TEST_F(UVRPCServerContextTest, SetContextWithCleanup) {
    bool cleanup_called = false;
    void* data = malloc(100);
    
    auto cleanup = [](void* data, void* user_data) {
        if (data) {
            free(data);
        }
        bool* cleanup_called = (bool*)user_data;
        if (cleanup_called) {
            *cleanup_called = true;
        }
    };
    
    uvrpc_context_t* ctx = uvrpc_context_new_with_cleanup(data, cleanup, &cleanup_called);
    uvrpc_server_set_context(server, ctx);
    
    /* The caller owns the context -- uvrpc_server_free() does not release it
     * -- so the cleanup callback runs here, not at server teardown. */
    uvrpc_context_free(ctx);
    EXPECT_TRUE(cleanup_called);
}

TEST_F(UVRPCServerContextTest, GetContextWhenNotSet) {
    uvrpc_context_t* ctx = uvrpc_server_get_context(server);
    EXPECT_EQ(ctx, nullptr);
}

TEST_F(UVRPCServerContextTest, SetNullContext) {
    uvrpc_server_set_context(server, nullptr);
    uvrpc_context_t* ctx = uvrpc_server_get_context(server);
    EXPECT_EQ(ctx, nullptr);
}

TEST_F(UVRPCServerContextTest, ReplaceContext) {
    void* data1 = malloc(100);
    uvrpc_context_t* ctx1 = uvrpc_context_new(data1);
    
    uvrpc_server_set_context(server, ctx1);
    uvrpc_context_t* retrieved1 = uvrpc_server_get_context(server);
    EXPECT_EQ(retrieved1, ctx1);
    
    // Replace with new context
    void* data2 = malloc(100);
    uvrpc_context_t* ctx2 = uvrpc_context_new(data2);
    uvrpc_server_set_context(server, ctx2);
    
    uvrpc_context_t* retrieved2 = uvrpc_server_get_context(server);
    EXPECT_EQ(retrieved2, ctx2);
    
    free(data1);
    free(data2);
    uvrpc_context_free(ctx1);
    uvrpc_context_free(ctx2);
}
