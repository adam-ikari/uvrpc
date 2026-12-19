#include <gtest/gtest.h>

#include <cstdio>

#include "uvrpc.h"
#include "../free_port.h"

class UVRPCClientConcurrencyTest : public ::testing::Test {
protected:
    uv_loop_t loop;
    uvrpc_config_t* config;
    uvrpc_client_t* client;
    
    void SetUp() override {
        uv_loop_init(&loop);
        config = uvrpc_config_new();
        uvrpc_config_set_address(config, "tcp://127.0.0.1:5555");
        uvrpc_config_set_loop(config, &loop);
        client = uvrpc_client_create(config);
    }
    
    void TearDown() override {
        if (client) {
            uvrpc_client_free(client);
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

TEST_F(UVRPCClientConcurrencyTest, SetMaxConcurrent) {
    int ret = uvrpc_client_set_max_concurrent(client, 10);
    EXPECT_EQ(ret, UVRPC_OK);
}

TEST_F(UVRPCClientConcurrencyTest, GetPendingCountInitial) {
    int pending = uvrpc_client_get_pending_count(client);
    EXPECT_EQ(pending, 0);
}

TEST_F(UVRPCClientConcurrencyTest, SetMaxConcurrentZero) {
    /* A value <= 0 restores the default (include/uvrpc.h). No getter exposes
     * it, so the observable part of the contract is the OK return -- which is
     * still more than the old test, that asserted nothing. */
    EXPECT_EQ(uvrpc_client_set_max_concurrent(client, 0), UVRPC_OK);
}

TEST_F(UVRPCClientConcurrencyTest, SetMaxConcurrentNegative) {
    EXPECT_EQ(uvrpc_client_set_max_concurrent(client, -1), UVRPC_OK);
}

TEST_F(UVRPCClientConcurrencyTest, SetMaxConcurrentLarge) {
    int ret = uvrpc_client_set_max_concurrent(client, 10000);
    EXPECT_EQ(ret, UVRPC_OK);
}

TEST_F(UVRPCClientConcurrencyTest, SetMaxConcurrentMultipleTimes) {
    uvrpc_client_set_max_concurrent(client, 10);
    uvrpc_client_set_max_concurrent(client, 20);
    uvrpc_client_set_max_concurrent(client, 30);
    
    int ret = uvrpc_client_set_max_concurrent(client, 50);
    EXPECT_EQ(ret, UVRPC_OK);
}

TEST_F(UVRPCClientConcurrencyTest, GetPendingCountAfterSetMaxConcurrent) {
    uvrpc_client_set_max_concurrent(client, 100);
    int pending = uvrpc_client_get_pending_count(client);
    // Should still be 0 since no requests have been made
    EXPECT_EQ(pending, 0);
}
/* --- Live quota check ---------------------------------------------------- */

/* TCP is the only in-process transport whose responses are asynchronous, so it
 * is the only one that can hold callback slots open long enough to observe the
 * quota. INPROC/SAMELOOP complete the round trip inside the call. */
#define QUOTA_TEST_ADDRESS "tcp://127.0.0.1:5573"

static void quota_ping_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    static const uint8_t payload = 7;
    uvrpc_request_send_response(req, UVRPC_OK, &payload, sizeof(payload));
}

static void quota_noop_response(uvrpc_response_t* resp, void* ctx) {
    (void)resp;
    (void)ctx;
}

static void quota_mark_connected(int status, void* ctx) {
    *(int*)ctx = (status == 0) ? 1 : -1;
}

TEST(UVRPCQuotaLiveTest, MaxConcurrentGatesSingleCalls) {
    uv_loop_t loop;
    ASSERT_EQ(uv_loop_init(&loop), 0);

    uvrpc_config_t* server_config = uvrpc_config_new();
    uvrpc_config_set_loop(server_config, &loop);
    uvrpc_config_set_address(server_config, QUOTA_TEST_ADDRESS);
    uvrpc_server_t* server = uvrpc_server_create(server_config);
    ASSERT_NE(server, nullptr);
    uvrpc_server_register(server, "ping", quota_ping_handler, nullptr);
    ASSERT_EQ(uvrpc_server_start(server), UVRPC_OK);

    const int quota = 5;
    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, QUOTA_TEST_ADDRESS);
    uvrpc_config_set_max_concurrent(client_config, quota);
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    ASSERT_NE(client, nullptr);

    int connected = 0;
    ASSERT_EQ(uvrpc_client_connect_with_callback(client, quota_mark_connected, &connected), UVRPC_OK);
    for (int i = 0; i < 200 && connected == 0; i++) {
        uv_run(&loop, UV_RUN_ONCE);
    }
    ASSERT_EQ(connected, 1);

    /* Nothing pumps the loop in between, so each accepted call keeps its slot. */
    int accepted = 0;
    int first_reject = UVRPC_OK;
    for (int i = 0; i < quota * 4; i++) {
        int ret = uvrpc_client_call(client, "ping", nullptr, 0, quota_noop_response, nullptr);
        if (ret == UVRPC_OK) {
            accepted++;
        } else {
            first_reject = ret;
            break;
        }
    }

    EXPECT_EQ(accepted, quota);
    EXPECT_EQ(first_reject, UVRPC_ERROR_RATE_LIMITED);
    EXPECT_EQ(uvrpc_client_get_pending_count(client), quota);

    /* Draining releases the slots; the counter must land on zero, not below. */
    for (int i = 0; i < 500 && uvrpc_client_get_pending_count(client) > 0; i++) {
        uv_run(&loop, UV_RUN_ONCE);
    }
    EXPECT_EQ(uvrpc_client_get_pending_count(client), 0);

    /* And the quota is usable again once the in-flight set is empty. */
    EXPECT_EQ(uvrpc_client_call(client, "ping", nullptr, 0, quota_noop_response, nullptr), UVRPC_OK);
    for (int i = 0; i < 500 && uvrpc_client_get_pending_count(client) > 0; i++) {
        uv_run(&loop, UV_RUN_ONCE);
    }
    EXPECT_EQ(uvrpc_client_get_pending_count(client), 0);

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    uvrpc_config_free(client_config);
    uvrpc_config_free(server_config);
    uv_run(&loop, UV_RUN_DEFAULT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}

/* A client that never connected owns no libuv handle. The client used to
 * create a uvasync scheduler, and with it a uv_async_t, that no code ever
 * read; uv_close() only queues, so even after uvrpc_client_free() the loop
 * still had a closing handle and uv_loop_close() returned UV_EBUSY until the
 * loop was turned once more. Nothing documents that extra turn, and nothing
 * needed the handle. */
TEST(UVRPCClientLifetime, AClientThatNeverConnectedLeavesNothingOnTheLoop) {
    uv_loop_t loop;
    ASSERT_EQ(0, uv_loop_init(&loop));

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_address(cfg, "tcp://127.0.0.1:5555");
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    ASSERT_NE(client, nullptr);

    uvrpc_client_free(client);

    /* Deliberately no uv_run(): closing the loop must not depend on pumping
     * handles the client created for no reason. */
    EXPECT_EQ(0, uv_loop_close(&loop));
}

/* The config struct is public: a caller may build one by zero-initialization
 * and never call the setters. Then max_pending_callbacks is 0, the routing
 * mask becomes 0xFFFFFFFF, and the first call with a callback writes at
 * pending_callbacks[msgid] -- far outside a zero-sized allocation. create()
 * is the last gate before the ring is used, so it applies the setter's rule. */
TEST(UVRPCClientLifetime, AZeroPendingRingFallsBackToTheDefault) {
    uv_loop_t loop;
    ASSERT_EQ(0, uv_loop_init(&loop));
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    uvrpc_config_t* server_config = uvrpc_config_new();
    uvrpc_config_set_loop(server_config, &loop);
    uvrpc_config_set_loop_registry(server_config, registry);
    uvrpc_config_set_address(server_config, "inproc://zero-ring");
    uvrpc_server_t* server = uvrpc_server_create(server_config);
    uvrpc_config_free(server_config);
    ASSERT_NE(server, nullptr);
    uvrpc_server_register(server, "ping", quota_ping_handler, nullptr);
    ASSERT_EQ(uvrpc_server_start(server), UVRPC_OK);

    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_loop_registry(client_config, registry);
    uvrpc_config_set_address(client_config, "inproc://zero-ring");
    /* What a zero-initialized struct carries, plus a msgid that makes an
     * unchecked mask index land far outside the ring. */
    client_config->max_pending_callbacks = 0;
    uvrpc_config_set_msgid_offset(client_config, 0xFFFFFFF0u);
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    uvrpc_config_free(client_config);
    ASSERT_NE(client, nullptr);

    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);
    EXPECT_EQ(uvrpc_client_call(client, "ping", nullptr, 0, quota_noop_response,
                                nullptr),
              UVRPC_OK);

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    uvbus_loop_registry_free(registry);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}

/* The config struct is public: a caller that zero-initializes it leaves
 * max_concurrent at 0. The setter reads that as "use the default", but
 * create() passed it through as "unlimited", so the documented default
 * silently disappeared. TCP, because its responses are asynchronous --
 * without pumping the loop the accepted calls keep their slots. */
TEST(UVRPCQuotaLiveTest, AZeroConfigFieldMeansTheDefault) {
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
    uvrpc_server_register(server, "ping", quota_ping_handler, nullptr);
    ASSERT_EQ(uvrpc_server_start(server), UVRPC_OK);

    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, address);
    /* What a zero-initialized struct carries; the setter would clamp it. */
    client_config->max_concurrent = 0;
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    uvrpc_config_free(client_config);
    ASSERT_NE(client, nullptr);

    int connected = 0;
    ASSERT_EQ(uvrpc_client_connect_with_callback(client, quota_mark_connected,
                                                 &connected),
              UVRPC_OK);
    for (int i = 0; i < 200 && connected == 0; i++) uv_run(&loop, UV_RUN_ONCE);
    ASSERT_EQ(connected, 1);

    int accepted = 0;
    int first_reject = UVRPC_OK;
    for (int i = 0; i < UVRPC_MAX_CONCURRENT_REQUESTS + 50; i++) {
        int ret = uvrpc_client_call(client, "ping", nullptr, 0,
                                    quota_noop_response, nullptr);
        if (ret == UVRPC_OK) {
            accepted++;
        } else {
            first_reject = ret;
            break;
        }
    }
    EXPECT_EQ(accepted, UVRPC_MAX_CONCURRENT_REQUESTS);
    EXPECT_EQ(first_reject, UVRPC_ERROR_RATE_LIMITED);

    for (int i = 0; i < 1000 && uvrpc_client_get_pending_count(client) > 0; i++) {
        uv_run(&loop, UV_RUN_ONCE);
    }

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    uvrpc_config_free(server_config);
    uv_run(&loop, UV_RUN_DEFAULT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}

/* Retrying a connect after a failed attempt must not leak the failed
 * attempt's transport block: connect used to allocate a second one over it,
 * and only the last is closed at teardown (uv_loop_close then returns EBUSY).
 * The port is held by a bound-but-not-listening socket, so both attempts fail
 * deterministically with ECONNREFUSED. */
TEST(UVRPCClientLifetime, RetryingAFailedConnectDoesNotLeakThePreviousAttempt) {
    uv_loop_t loop;
    ASSERT_EQ(0, uv_loop_init(&loop));

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(fd, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ASSERT_EQ(0, bind(fd, (struct sockaddr*)&addr, sizeof(addr)));
    socklen_t len = sizeof(addr);
    ASSERT_EQ(0, getsockname(fd, (struct sockaddr*)&addr, &len));

    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d",
             (int)ntohs(addr.sin_port));

    uvrpc_config_t* cfg = uvrpc_config_new();
    uvrpc_config_set_loop(cfg, &loop);
    uvrpc_config_set_address(cfg, address);
    uvrpc_client_t* client = uvrpc_client_create(cfg);
    uvrpc_config_free(cfg);
    ASSERT_NE(client, nullptr);

    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);
    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
    close(fd);

    /* Retry without an explicit disconnect first. */
    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);
    for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);

    uvrpc_client_free(client);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}

/* Two msgids with the same low bits share a ring slot, and a call that finds
 * it occupied is refused, not queued (brain: ring-buffer-over-uthash). With
 * the minimum ring of 64 slots the 65th call must collide with the first;
 * the 64 accepted ones drain normally afterwards. */
TEST(UVRPCQuotaLiveTest, ARingCollisionIsRefusedAndRecovers) {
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
    uvrpc_server_register(server, "ping", quota_ping_handler, nullptr);
    ASSERT_EQ(uvrpc_server_start(server), UVRPC_OK);

    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, address);
    uvrpc_config_set_max_pending_callbacks(client_config, 64);
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    uvrpc_config_free(client_config);
    ASSERT_NE(client, nullptr);

    int connected = 0;
    ASSERT_EQ(uvrpc_client_connect_with_callback(client, quota_mark_connected,
                                                 &connected),
              UVRPC_OK);
    for (int i = 0; i < 200 && connected == 0; i++) uv_run(&loop, UV_RUN_ONCE);
    ASSERT_EQ(connected, 1);

    int accepted = 0;
    int refused = 0;
    for (int i = 0; i < 65; i++) {
        int ret = uvrpc_client_call(client, "ping", nullptr, 0,
                                    quota_noop_response, nullptr);
        if (ret == UVRPC_OK) {
            accepted++;
        } else {
            EXPECT_EQ(ret, UVRPC_ERROR_CALLBACK_LIMIT);
            refused++;
        }
    }
    EXPECT_EQ(accepted, 64);
    EXPECT_EQ(refused, 1);
    EXPECT_EQ(uvrpc_client_get_pending_count(client), 64);

    for (int i = 0; i < 2000 && uvrpc_client_get_pending_count(client) > 0; i++) {
        uv_run(&loop, UV_RUN_ONCE);
    }
    EXPECT_EQ(uvrpc_client_get_pending_count(client), 0);

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    uvrpc_config_free(server_config);
    uv_run(&loop, UV_RUN_DEFAULT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}

/* A batch that hits a ring collision partway has already registered and sent
 * the entries before it. It reports the whole batch as failed, so it must
 * take those slots back (brain: ring-buffer-over-uthash). */
TEST(UVRPCQuotaLiveTest, ABatchRefusalRollsBackRegisteredSlots) {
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
    uvrpc_server_register(server, "ping", quota_ping_handler, nullptr);
    ASSERT_EQ(uvrpc_server_start(server), UVRPC_OK);

    uvrpc_config_t* client_config = uvrpc_config_new();
    uvrpc_config_set_loop(client_config, &loop);
    uvrpc_config_set_address(client_config, address);
    uvrpc_config_set_max_pending_callbacks(client_config, 64);
    uvrpc_client_t* client = uvrpc_client_create(client_config);
    uvrpc_config_free(client_config);
    ASSERT_NE(client, nullptr);

    int connected = 0;
    ASSERT_EQ(uvrpc_client_connect_with_callback(client, quota_mark_connected,
                                                 &connected),
              UVRPC_OK);
    for (int i = 0; i < 200 && connected == 0; i++) uv_run(&loop, UV_RUN_ONCE);
    ASSERT_EQ(connected, 1);

    const char* methods[65];
    const uint8_t* params[65];
    size_t sizes[65];
    uvrpc_callback_t callbacks[65];
    void* contexts[65];
    for (int i = 0; i < 65; i++) {
        methods[i] = "ping";
        params[i] = nullptr;
        sizes[i] = 0;
        callbacks[i] = quota_noop_response;
        contexts[i] = nullptr;
    }

    EXPECT_EQ(uvrpc_client_call_batch(client, methods, params, sizes, callbacks,
                                      contexts, 65),
              UVRPC_ERROR_CALLBACK_LIMIT);
    EXPECT_EQ(uvrpc_client_get_pending_count(client), 0)
        << "the slots taken before the refusal were not rolled back";

    for (int i = 0; i < 2000 && uvrpc_client_get_pending_count(client) > 0; i++) {
        uv_run(&loop, UV_RUN_ONCE);
    }

    uvrpc_client_free(client);
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    uvrpc_config_free(server_config);
    uv_run(&loop, UV_RUN_DEFAULT);
    EXPECT_EQ(0, uv_loop_close(&loop));
}
