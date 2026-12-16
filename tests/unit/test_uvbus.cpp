#include <gtest/gtest.h>
#include "uvbus.h"

class UVBUSTest : public ::testing::Test {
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
        uv_loop_close(&loop);
    }
};

namespace {

/* uvbus_connect_with_callback() is public API with no in-tree caller: the
 * callback it installs is the only report a caller gets that the connection
 * came up. Record what the transport actually delivers. */
struct ConnectProbe {
    int calls = 0;
    uvbus_error_t status = UVBUS_ERROR;
    void* ctx = nullptr;
};

void RecordConnect(uvbus_error_t status, void* ctx) {
    auto* probe = static_cast<ConnectProbe*>(ctx);
    probe->calls++;
    probe->status = status;
    probe->ctx = ctx;
}

}  // namespace

TEST_F(UVBUSTest, ConnectWithCallbackReportsStatusAndContext) {
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    uvbus_config_t* server_config = uvbus_config_new();
    ASSERT_NE(server_config, nullptr);
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "inproc://connect_with_callback");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* server = uvbus_server_new(server_config);
    ASSERT_NE(server, nullptr);

    uvbus_config_t* client_config = uvbus_config_new();
    ASSERT_NE(client_config, nullptr);
    uvbus_config_set_loop(client_config, &loop);
    uvbus_config_set_loop_registry(client_config, registry);
    uvbus_config_set_address(client_config, "inproc://connect_with_callback");
    uvbus_config_set_transport(client_config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* client = uvbus_client_new(client_config);
    ASSERT_NE(client, nullptr);

    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);

    ConnectProbe probe;
    ASSERT_EQ(uvbus_connect_with_callback(client, RecordConnect, &probe),
              UVBUS_OK);

    /* INPROC connects on the spot; pump anyway so the test does not depend
     * on that being synchronous. */
    for (int i = 0; i < 10 && probe.calls == 0; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    EXPECT_EQ(probe.calls, 1) << "callback did not run exactly once";
    EXPECT_EQ(probe.status, UVBUS_OK);
    EXPECT_EQ(probe.ctx, static_cast<void*>(&probe));
    EXPECT_TRUE(uvbus_is_connected(client));

    uvbus_free(client);
    uvbus_free(server);
    uvbus_config_free(client_config);
    uvbus_config_free(server_config);
    uvbus_loop_registry_free(registry);
}

TEST_F(UVBUSTest, ConnectWithCallbackRejectsServerAndNullBus) {
    ConnectProbe probe;
    EXPECT_EQ(uvbus_connect_with_callback(nullptr, RecordConnect, &probe),
              UVBUS_ERROR_INVALID_PARAM);
    EXPECT_EQ(probe.calls, 0);

    uvbus_config_t* server_config = uvbus_config_new();
    ASSERT_NE(server_config, nullptr);
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_address(server_config, "inproc://connect_cb_reject");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* server = uvbus_server_new(server_config);
    ASSERT_NE(server, nullptr);

    /* A server endpoint has nothing to connect to. */
    EXPECT_EQ(uvbus_connect_with_callback(server, RecordConnect, &probe),
              UVBUS_ERROR_INVALID_PARAM);
    EXPECT_EQ(probe.calls, 0);

    uvbus_free(server);
    uvbus_config_free(server_config);
}

TEST_F(UVBUSTest, CreateServerConfig) {
    uvbus_config_t* config = uvbus_config_new();
    ASSERT_NE(config, nullptr);
    uvbus_config_free(config);
}

TEST_F(UVBUSTest, FreeNullServerConfig) {
    uvbus_config_free(nullptr);
    // Should not crash
}

TEST_F(UVBUSTest, CreateServerConfigAndSetOptions) {
    uvbus_config_t* config = uvbus_config_new();
    ASSERT_NE(config, nullptr);
    
    // Test setting config options
    uvbus_config_set_address(config, "tcp://127.0.0.1:5555");
    uvbus_config_set_loop(config, &loop);
    
    uvbus_config_free(config);
}

TEST_F(UVBUSTest, SetNullAddress) {
    uvbus_config_t* config = uvbus_config_new();
    ASSERT_NE(config, nullptr);
    
    uvbus_config_set_address(config, nullptr);
    
    uvbus_config_free(config);
}

TEST_F(UVBUSTest, SetEmptyAddress) {
    uvbus_config_t* config = uvbus_config_new();
    ASSERT_NE(config, nullptr);
    
    uvbus_config_set_address(config, "");
    
    uvbus_config_free(config);
}