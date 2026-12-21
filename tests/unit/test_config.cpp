#include <gtest/gtest.h>
#include "uvrpc.h"

class UVRPCConfigTest : public ::testing::Test {
protected:
    uvrpc_config_t* config;
    
    void SetUp() override {
        config = uvrpc_config_new();
        ASSERT_NE(config, nullptr);
    }
    
    void TearDown() override {
        uvrpc_config_free(config);
    }
};

TEST_F(UVRPCConfigTest, CreateAndFreeConfig) {
    // Config created in SetUp, freed in TearDown
    EXPECT_NE(config, nullptr);
}

TEST_F(UVRPCConfigTest, DoubleFreeConfig) {
    uvrpc_config_free(config);
    config = nullptr;
    
    // Second free should not crash
    uvrpc_config_free(nullptr);
}

TEST_F(UVRPCConfigTest, SetAddress) {
    uvrpc_config_t* result = uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
    EXPECT_EQ(result, config);
}

TEST_F(UVRPCConfigTest, SetNullAddress) {
    uvrpc_config_t* result = uvrpc_config_set_address(config, nullptr);
    EXPECT_EQ(result, nullptr);
}

TEST_F(UVRPCConfigTest, SetEmptyAddress) {
    uvrpc_config_t* result = uvrpc_config_set_address(config, "");
    EXPECT_EQ(result, config);
}

TEST_F(UVRPCConfigTest, SetTransportType) {
    uvrpc_config_t* result = uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);
    EXPECT_EQ(result, config);
    
    result = uvrpc_config_set_transport(config, UVBUS_TRANSPORT_IPC);
    EXPECT_EQ(result, config);
}

TEST_F(UVRPCConfigTest, SetMaxConcurrent) {
    uvrpc_config_t* result = uvrpc_config_set_max_concurrent(config, 100);
    EXPECT_EQ(result, config);
}

/* The setters clamp instead of storing nonsense, and the clamp is the
 * contract callers rely on: zero or negative means "use the default", not
 * "allow nothing". The case above only checked the returned pointer, so any
 * stored value would have passed. */
TEST_F(UVRPCConfigTest, SetMaxConcurrentClampsNonPositiveToDefault) {
    EXPECT_EQ(uvrpc_config_set_max_concurrent(config, 7), config);
    EXPECT_EQ(config->max_concurrent, 7);

    EXPECT_EQ(uvrpc_config_set_max_concurrent(config, 0), config);
    EXPECT_EQ(config->max_concurrent, UVRPC_MAX_CONCURRENT_REQUESTS);

    EXPECT_EQ(uvrpc_config_set_max_concurrent(config, -3), config);
    EXPECT_EQ(config->max_concurrent, UVRPC_MAX_CONCURRENT_REQUESTS);
}

TEST_F(UVRPCConfigTest, SetTimeoutKeepsOnlyPositiveValues) {
    EXPECT_EQ(uvrpc_config_set_timeout(config, 250), config);
    EXPECT_EQ(config->timeout_ms, 250);

    EXPECT_EQ(uvrpc_config_set_timeout(config, 0), config);
    EXPECT_EQ(config->timeout_ms, 0);

    EXPECT_EQ(uvrpc_config_set_timeout(config, -1), config);
    EXPECT_EQ(config->timeout_ms, 0);
}

/* The callback table is indexed with a bitmask, so a size that is not a power
 * of two would map two msgids onto one slot. Invalid sizes fall back to the
 * documented default instead of being stored. */
TEST_F(UVRPCConfigTest, SetMaxPendingCallbacksAcceptsOnlyPowerOfTwoInRange) {
    EXPECT_EQ(uvrpc_config_set_max_pending_callbacks(config, 256), config);
    EXPECT_EQ(config->max_pending_callbacks, 256);

    EXPECT_EQ(uvrpc_config_set_max_pending_callbacks(config, 1000), config);
    EXPECT_EQ(config->max_pending_callbacks, UVRPC_DEFAULT_PENDING_CALLBACKS);

    EXPECT_EQ(uvrpc_config_set_max_pending_callbacks(config, 32), config);
    EXPECT_EQ(config->max_pending_callbacks, UVRPC_DEFAULT_PENDING_CALLBACKS);

    EXPECT_EQ(uvrpc_config_set_max_pending_callbacks(
                  config, UVRPC_MAX_PENDING_CALLBACKS * 2),
              config);
    EXPECT_EQ(config->max_pending_callbacks, UVRPC_DEFAULT_PENDING_CALLBACKS);

    EXPECT_EQ(uvrpc_config_set_max_pending_callbacks(nullptr, 256), nullptr);
}

TEST_F(UVRPCConfigTest, SetMsgidOffset) {
    uvrpc_config_t* result = uvrpc_config_set_msgid_offset(config, 1000);
    EXPECT_EQ(result, config);
}

TEST_F(UVRPCConfigTest, MultipleConfigurations) {
    // Create multiple config instances
    uvrpc_config_t* config1 = uvrpc_config_new();
    uvrpc_config_t* config2 = uvrpc_config_new();
    
    ASSERT_NE(config1, nullptr);
    ASSERT_NE(config2, nullptr);
    ASSERT_NE(config1, config2);
    
    // Configure them differently
    uvrpc_config_set_address(config1, "tcp://127.0.0.1:5555");
    uvrpc_config_set_address(config2, "tcp://127.0.0.1:6666");
    
    // Cleanup
    uvrpc_config_free(config1);
    uvrpc_config_free(config2);
}

TEST_F(UVRPCConfigTest, SetMultipleOptions) {
    // Set multiple options in sequence
    uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
    uvrpc_config_set_transport(config, UVBUS_TRANSPORT_TCP);
    uvrpc_config_set_max_concurrent(config, 100);
    
    // All setters should return config pointer
    EXPECT_NE(config, nullptr);
}

TEST_F(UVRPCConfigTest, SetLoop) {
    uv_loop_t loop;
    uv_loop_init(&loop);
    
    uvrpc_config_t* result = uvrpc_config_set_loop(config, &loop);
    EXPECT_EQ(result, config);
    
    EXPECT_EQ(0, uv_loop_close(&loop));
}
/* The address prefix selects the transport, and an address without a known
 * prefix keeps the current one. Nothing asserted either half before: a
 * regression here would send a request to the wrong transport driver.
 */
TEST_F(UVRPCConfigTest, AddressPrefixSelectsTheTransport) {
    struct {
        const char* address;
        uvbus_transport_type_t expected;
    } cases[] = {
        {"tcp://127.0.0.1:5555", UVBUS_TRANSPORT_TCP},
        {"udp://127.0.0.1:5555", UVBUS_TRANSPORT_UDP},
        {"ipc:///tmp/uvrpc_test.sock", UVBUS_TRANSPORT_IPC},
        {"inproc://name", UVBUS_TRANSPORT_INPROC},
        {"sameloop://name", UVBUS_TRANSPORT_SAMELOOP},
    };
    for (const auto& c : cases) {
        ASSERT_NE(uvrpc_config_set_address(config, c.address), nullptr) << c.address;
        EXPECT_EQ(config->transport, c.expected) << c.address;
    }

    /* No known prefix: the transport set last stays. */
    ASSERT_NE(uvrpc_config_set_address(config, "127.0.0.1:5555"), nullptr);
    EXPECT_EQ(config->transport, UVBUS_TRANSPORT_SAMELOOP);
}
