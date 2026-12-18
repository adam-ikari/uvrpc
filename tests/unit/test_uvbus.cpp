#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "tests/free_port.h"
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
        EXPECT_EQ(0, uv_loop_close(&loop));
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

/* Sibling transports must agree on this contract: the connect callback is
 * the only report a caller gets that the connection came up. Table-driven
 * over all five, as the transport-drift rule requires -- a fix verified on
 * one transport is how the other four fell behind six times already. */
TEST_F(UVBUSTest, ConnectWithCallbackReportsStatusOnEveryTransport) {
    struct Case {
        uvbus_transport_type_t type;
        const char* label;
    };
    const Case cases[] = {
        {UVBUS_TRANSPORT_TCP, "TCP"},
        {UVBUS_TRANSPORT_IPC, "IPC"},
        {UVBUS_TRANSPORT_UDP, "UDP"},
        {UVBUS_TRANSPORT_INPROC, "INPROC"},
        {UVBUS_TRANSPORT_SAMELOOP, "SAMELOOP"},
    };

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    for (const Case& c : cases) {
        char address[200];
        char ipc_path[128] = {0};
        if (c.type == UVBUS_TRANSPORT_TCP || c.type == UVBUS_TRANSPORT_UDP) {
            int port = acceptance_free_port();
            ASSERT_GT(port, 0) << c.label;
            snprintf(address, sizeof(address), "%s://127.0.0.1:%d",
                     c.type == UVBUS_TRANSPORT_TCP ? "tcp" : "udp", port);
        } else if (c.type == UVBUS_TRANSPORT_IPC) {
            snprintf(ipc_path, sizeof(ipc_path), "/tmp/uvrpc_connect_cb_%d.sock",
                     static_cast<int>(getpid()));
            unlink(ipc_path);
            snprintf(address, sizeof(address), "ipc://%s", ipc_path);
        } else if (c.type == UVBUS_TRANSPORT_INPROC) {
            snprintf(address, sizeof(address), "inproc://connect_cb");
        } else {
            snprintf(address, sizeof(address), "sameloop://connect_cb");
        }

        uvbus_config_t* server_config = uvbus_config_new();
        ASSERT_NE(server_config, nullptr);
        uvbus_config_set_loop(server_config, &loop);
        uvbus_config_set_loop_registry(server_config, registry);
        uvbus_config_set_address(server_config, address);
        uvbus_config_set_transport(server_config, c.type);
        uvbus_t* server = uvbus_server_new(server_config);
        uvbus_config_free(server_config);
        ASSERT_NE(server, nullptr) << c.label;
        ASSERT_EQ(uvbus_listen(server), UVBUS_OK) << c.label;

        uvbus_config_t* client_config = uvbus_config_new();
        ASSERT_NE(client_config, nullptr);
        uvbus_config_set_loop(client_config, &loop);
        uvbus_config_set_loop_registry(client_config, registry);
        uvbus_config_set_address(client_config, address);
        uvbus_config_set_transport(client_config, c.type);
        uvbus_t* client = uvbus_client_new(client_config);
        uvbus_config_free(client_config);
        ASSERT_NE(client, nullptr) << c.label;

        ConnectProbe probe;
        ASSERT_EQ(uvbus_connect_with_callback(client, RecordConnect, &probe),
                  UVBUS_OK) << c.label;

        /* TCP/IPC report from the loop; the in-process pair may report on
         * the spot. Bounded pump so a missing callback fails instead of
         * hanging, with a sleep so a real socket connect has time to land. */
        for (int i = 0; i < 500 && probe.calls == 0; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }

        EXPECT_EQ(probe.calls, 1) << c.label << ": callback did not run once";
        EXPECT_EQ(probe.status, UVBUS_OK) << c.label;
        EXPECT_EQ(probe.ctx, static_cast<void*>(&probe)) << c.label;
        EXPECT_TRUE(uvbus_is_connected(client)) << c.label;

        /* The callback was for that one attempt. A later plain connect on the
         * same bus must not report through it again: the probe (and in real
         * use whatever the ctx owns) is entitled to be gone once the first
         * connect returned. */
        uvbus_disconnect(client);
        for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
        ASSERT_EQ(uvbus_connect(client), UVBUS_OK) << c.label;
        for (int i = 0; i < 100; i++) uv_run(&loop, UV_RUN_NOWAIT);
        EXPECT_EQ(probe.calls, 1)
            << c.label << ": the one-shot callback fired on a later connect";

        uvbus_free(client);
        uvbus_free(server);
        for (int i = 0; i < 20; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        if (ipc_path[0]) {
            unlink(ipc_path);
        }
    }

    uvbus_loop_registry_free(registry);
}

/* A callback armed for an attempt that was refused synchronously must not be
 * the one a later connect reports through.
 *
 * uvbus_connect_with_callback() stores the pair on the transport before
 * calling connect(), and nothing clears it when connect() refuses on the
 * spot. SAMELOOP's fixed table is what makes that refusal reachable: the
 * connect over the limit returns UVBUS_ERROR_MAX_CLIENTS without ever
 * scheduling a callback. A later plain uvbus_connect() on the same bus then
 * succeeds and invokes the stale callback -- with a ctx its owner was
 * entitled to free once the refused call returned an error. */
TEST_F(UVBUSTest, ConnectCallbackFromARefusedAttemptDoesNotFireLater) {
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    uvbus_config_t* server_config = uvbus_config_new();
    ASSERT_NE(server_config, nullptr);
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "sameloop://stale_cb");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_SAMELOOP);
    uvbus_t* server = uvbus_server_new(server_config);
    uvbus_config_free(server_config);
    ASSERT_NE(server, nullptr);
    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);

    auto make_client = [&]() -> uvbus_t* {
        uvbus_config_t* config = uvbus_config_new();
        if (!config) return nullptr;
        uvbus_config_set_loop(config, &loop);
        uvbus_config_set_loop_registry(config, registry);
        uvbus_config_set_address(config, "sameloop://stale_cb");
        uvbus_config_set_transport(config, UVBUS_TRANSPORT_SAMELOOP);
        uvbus_t* client = uvbus_client_new(config);
        uvbus_config_free(config);
        return client;
    };

    /* Fill the table until it refuses -- the capacity is the transport's
     * private constant, so the test learns it instead of hard-coding it. */
    enum { MAX_FILLERS = 256 };
    uvbus_t* fillers[MAX_FILLERS];
    int filler_count = 0;
    uvbus_t* refused_plain = nullptr;
    while (filler_count < MAX_FILLERS) {
        uvbus_t* client = make_client();
        ASSERT_NE(client, nullptr);
        if (uvbus_connect(client) != UVBUS_OK) {
            refused_plain = client;
            break;
        }
        fillers[filler_count++] = client;
    }
    ASSERT_NE(refused_plain, nullptr) << "the transport never reported full";
    ASSERT_GT(filler_count, 0);

    uvbus_t* stale = make_client();
    ASSERT_NE(stale, nullptr);
    ConnectProbe probe;
    EXPECT_NE(uvbus_connect_with_callback(stale, RecordConnect, &probe),
              UVBUS_OK);
    EXPECT_EQ(probe.calls, 0) << "the refused connect reported through its callback";

    /* One slot frees, then the same bus connects through the plain entry
     * point. The refused attempt's callback must not be what answers. */
    uvbus_free(fillers[--filler_count]);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    EXPECT_EQ(uvbus_connect(stale), UVBUS_OK);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(probe.calls, 0)
        << "the callback of a refused connect fired on a later connect";

    uvbus_free(stale);
    uvbus_free(refused_plain);
    for (int i = 0; i < filler_count; i++) {
        uvbus_free(fillers[i]);
    }
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uvbus_free(server);
    uvbus_loop_registry_free(registry);
}

/* Sibling transports must agree on what a send from the server means.
 * uvbus.h documents uvbus_send() as "send data to all connected clients
 * (server only)", and TCP, IPC, INPROC and SAMELOOP all implement exactly
 * that. UDP was the one that returned UVBUS_ERROR_INVALID_PARAM ("UDP server
 * needs a target for send") even though the same transport has a working
 * broadcast. Table-driven over all five, as the transport-drift rule
 * requires. */
namespace {
struct RecvProbe {
    int calls = 0;
    size_t size = 0;
    uint8_t data[64] = {0};
};

void RecordRecv(const uint8_t* data, size_t size, void* client_ctx,
                void* server_ctx) {
    (void)client_ctx;
    auto* probe = static_cast<RecvProbe*>(server_ctx);
    if (!probe) return;
    probe->calls++;
    probe->size = size;
    if (size <= sizeof(probe->data)) {
        memcpy(probe->data, data, size);
    }
}
}  // namespace

TEST_F(UVBUSTest, ServerSendReachesClientsOnEveryTransport) {
    struct Case {
        uvbus_transport_type_t type;
        const char* label;
    };
    const Case cases[] = {
        {UVBUS_TRANSPORT_TCP, "TCP"},
        {UVBUS_TRANSPORT_IPC, "IPC"},
        {UVBUS_TRANSPORT_UDP, "UDP"},
        {UVBUS_TRANSPORT_INPROC, "INPROC"},
        {UVBUS_TRANSPORT_SAMELOOP, "SAMELOOP"},
    };
    const char payload[] = "hello";

    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    for (const Case& c : cases) {
        char address[200];
        char ipc_path[128] = {0};
        if (c.type == UVBUS_TRANSPORT_TCP || c.type == UVBUS_TRANSPORT_UDP) {
            int port = acceptance_free_port();
            ASSERT_GT(port, 0) << c.label;
            snprintf(address, sizeof(address), "%s://127.0.0.1:%d",
                     c.type == UVBUS_TRANSPORT_TCP ? "tcp" : "udp", port);
        } else if (c.type == UVBUS_TRANSPORT_IPC) {
            snprintf(ipc_path, sizeof(ipc_path), "/tmp/uvrpc_server_send_%d.sock",
                     static_cast<int>(getpid()));
            unlink(ipc_path);
            snprintf(address, sizeof(address), "ipc://%s", ipc_path);
        } else if (c.type == UVBUS_TRANSPORT_INPROC) {
            snprintf(address, sizeof(address), "inproc://server_send");
        } else {
            snprintf(address, sizeof(address), "sameloop://server_send");
        }

        uvbus_config_t* server_config = uvbus_config_new();
        ASSERT_NE(server_config, nullptr);
        uvbus_config_set_loop(server_config, &loop);
        uvbus_config_set_loop_registry(server_config, registry);
        uvbus_config_set_address(server_config, address);
        uvbus_config_set_transport(server_config, c.type);
        uvbus_t* server = uvbus_server_new(server_config);
        uvbus_config_free(server_config);
        ASSERT_NE(server, nullptr) << c.label;
        ASSERT_EQ(uvbus_listen(server), UVBUS_OK) << c.label;

        RecvProbe probe;
        uvbus_config_t* client_config = uvbus_config_new();
        ASSERT_NE(client_config, nullptr);
        uvbus_config_set_loop(client_config, &loop);
        uvbus_config_set_loop_registry(client_config, registry);
        uvbus_config_set_address(client_config, address);
        uvbus_config_set_transport(client_config, c.type);
        uvbus_config_set_recv_callback(client_config, RecordRecv, &probe);
        uvbus_t* client = uvbus_client_new(client_config);
        uvbus_config_free(client_config);
        ASSERT_NE(client, nullptr) << c.label;
        ASSERT_EQ(uvbus_connect(client), UVBUS_OK) << c.label;

        for (int i = 0; i < 500 && !uvbus_is_connected(client); i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }
        ASSERT_TRUE(uvbus_is_connected(client)) << c.label;
        /* Let the accept (TCP/IPC) and the UDP registration land before the
         * server has to know the client. */
        for (int i = 0; i < 100; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }

        EXPECT_EQ(uvbus_send(server, reinterpret_cast<const uint8_t*>(payload),
                             sizeof(payload) - 1),
                  UVBUS_OK) << c.label;

        for (int i = 0; i < 500 && probe.calls == 0; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }
        EXPECT_EQ(probe.calls, 1) << c.label << ": the client received nothing";
        EXPECT_EQ(probe.size, sizeof(payload) - 1) << c.label;
        EXPECT_EQ(memcmp(probe.data, payload, sizeof(payload) - 1), 0) << c.label;

        uvbus_free(client);
        uvbus_free(server);
        for (int i = 0; i < 20; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        if (ipc_path[0]) {
            unlink(ipc_path);
        }
    }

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

/* A failed connect must not leave the transport claiming it succeeded.
 *
 * SAMELOOP keeps a fixed table of 64 clients (SAMELOOP_MAX_CLIENTS in the
 * transport). The 65th connect reports UVBUS_ERROR_MAX_CLIENTS, but it set
 * is_connected before checking the table, so uvbus_is_connected() answered 1
 * for a transport with no client registered behind it -- and uvbus_client_send
 * then passed its own connected check only to fail deeper down.
 *
 * The capacity is the transport's private constant, so the test fills the
 * table until it refuses instead of hard-coding how big it is. */
TEST_F(UVBUSTest, SameloopConnectAtCapacityDoesNotReportConnected) {
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    uvbus_config_t* server_config = uvbus_config_new();
    ASSERT_NE(server_config, nullptr);
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "sameloop://capacity");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_SAMELOOP);
    uvbus_t* server = uvbus_server_new(server_config);
    uvbus_config_free(server_config);
    ASSERT_NE(server, nullptr);
    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);

    auto make_client = [&]() -> uvbus_t* {
        uvbus_config_t* config = uvbus_config_new();
        if (!config) return nullptr;
        uvbus_config_set_loop(config, &loop);
        uvbus_config_set_loop_registry(config, registry);
        uvbus_config_set_address(config, "sameloop://capacity");
        uvbus_config_set_transport(config, UVBUS_TRANSPORT_SAMELOOP);
        uvbus_t* client = uvbus_client_new(config);
        uvbus_config_free(config);
        return client;
    };

    enum { kMaxTracked = 256 };
    uvbus_t* connected[kMaxTracked];
    int connected_count = 0;
    uvbus_t* refused = nullptr;

    for (int i = 0; i < kMaxTracked; i++) {
        uvbus_t* client = make_client();
        ASSERT_NE(client, nullptr) << i;
        uvbus_error_t err = uvbus_connect(client);
        if (err == UVBUS_OK) {
            ASSERT_TRUE(uvbus_is_connected(client)) << i;
            connected[connected_count++] = client;
            continue;
        }
        EXPECT_EQ(err, UVBUS_ERROR_MAX_CLIENTS);
        /* The transport refused; it must not claim a connection exists. */
        EXPECT_FALSE(uvbus_is_connected(client));
        refused = client;
        break;
    }

    ASSERT_NE(refused, nullptr) << "the transport never refused a connect";
    ASSERT_EQ(connected_count, 64) << "SAMELOOP_MAX_CLIENTS changed; update the pin";

    uvbus_free(refused);
    for (int i = 0; i < connected_count; i++) {
        uvbus_free(connected[i]);
    }
    uvbus_free(server);
    uvbus_loop_registry_free(registry);
}

/* A send to a peer that is gone must not report success.
 *
 * When the server is freed, every transport detaches or closes its clients and
 * tells the layer above (that report is what client_sees_close pins). The
 * transport's own is_connected flag was left alone, though: uvbus_is_connected()
 * kept answering 1, and a send to the departed peer walked into the transport
 * and returned UVBUS_OK -- INPROC and SAMELOOP had no endpoint/callback left
 * and dropped the frame, the socket transports wrote into a half-closed
 * connection. Success for a frame nobody can receive is the same lie as a
 * connection flag that outlives its connection.
 *
 * UDP is absent on purpose: it has no connection to lose, so there is no close
 * to observe and a datagram to a departed peer is indistinguishable from one
 * that arrives. */
TEST_F(UVBUSTest, SendAfterPeerGoneDoesNotReportSuccess) {
    struct Case {
        uvbus_transport_type_t type;
        const char* label;
    };
    const Case cases[] = {
        {UVBUS_TRANSPORT_INPROC, "INPROC"},
        {UVBUS_TRANSPORT_SAMELOOP, "SAMELOOP"},
        {UVBUS_TRANSPORT_TCP, "TCP"},
        {UVBUS_TRANSPORT_IPC, "IPC"},
    };

    for (const Case& c : cases) {
        uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
        ASSERT_NE(registry, nullptr) << c.label;

        char address[200];
        char ipc_path[128] = {0};
        if (c.type == UVBUS_TRANSPORT_TCP) {
            int port = acceptance_free_port();
            ASSERT_GT(port, 0) << c.label;
            snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);
        } else if (c.type == UVBUS_TRANSPORT_IPC) {
            snprintf(ipc_path, sizeof(ipc_path), "/tmp/uvrpc_peer_gone_%d.sock",
                     static_cast<int>(getpid()));
            unlink(ipc_path);
            snprintf(address, sizeof(address), "ipc://%s", ipc_path);
        } else if (c.type == UVBUS_TRANSPORT_INPROC) {
            snprintf(address, sizeof(address), "inproc://peer_gone");
        } else {
            snprintf(address, sizeof(address), "sameloop://peer_gone");
        }

        uvbus_config_t* server_config = uvbus_config_new();
        ASSERT_NE(server_config, nullptr) << c.label;
        uvbus_config_set_loop(server_config, &loop);
        uvbus_config_set_loop_registry(server_config, registry);
        uvbus_config_set_address(server_config, address);
        uvbus_config_set_transport(server_config, c.type);
        uvbus_t* server = uvbus_server_new(server_config);
        uvbus_config_free(server_config);
        ASSERT_NE(server, nullptr) << c.label;
        ASSERT_EQ(uvbus_listen(server), UVBUS_OK) << c.label;

        uvbus_config_t* client_config = uvbus_config_new();
        ASSERT_NE(client_config, nullptr) << c.label;
        uvbus_config_set_loop(client_config, &loop);
        uvbus_config_set_loop_registry(client_config, registry);
        uvbus_config_set_address(client_config, address);
        uvbus_config_set_transport(client_config, c.type);
        uvbus_t* client = uvbus_client_new(client_config);
        uvbus_config_free(client_config);
        ASSERT_NE(client, nullptr) << c.label;
        ASSERT_EQ(uvbus_connect(client), UVBUS_OK) << c.label;

        /* TCP/IPC finish the connect from the loop; the in-process pair does it
         * on the spot. */
        for (int i = 0; i < 500 && !uvbus_is_connected(client); i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }
        ASSERT_TRUE(uvbus_is_connected(client)) << c.label;

        uvbus_free(server);

        /* Socket transports learn about the close from the loop, so give the
         * EOF a bounded chance to arrive. */
        for (int i = 0; i < 500 && uvbus_is_connected(client); i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }
        EXPECT_FALSE(uvbus_is_connected(client))
            << c.label << ": the peer is gone but the transport still reports connected";

        uvbus_error_t err = uvbus_send(client, reinterpret_cast<const uint8_t*>("ping"), 5);
        EXPECT_NE(err, UVBUS_OK)
            << c.label << ": a send to a departed peer reported success";

        uvbus_free(client);
        for (int i = 0; i < 20; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
        }
        uvbus_loop_registry_free(registry);
        if (ipc_path[0]) {
            unlink(ipc_path);
        }
    }
}

/* The TLS setter is the gate that keeps a no-TLS build from marking a config
 * as encrypted: the transports trust tls_enabled, and the implementation behind
 * it is a stub in that build. It is also the documented way to turn TLS back
 * off, so both directions are pinned, in whichever build this runs. */
TEST_F(UVBUSTest, SetTlsObeysTheBuildAndCanBeTurnedOff) {
    uvbus_config_t* config = uvbus_config_new();
    ASSERT_NE(config, nullptr);

    uvbus_tls_config_t tls = {};

    /* No config: refused in every build. */
    EXPECT_EQ(uvbus_config_set_tls(nullptr, &tls), nullptr);

#ifdef UVRPC_ENABLE_TLS
    EXPECT_EQ(uvbus_config_set_tls(config, &tls), config);
    EXPECT_EQ(config->tls_enabled, 1);

    /* NULL is the documented "disable", not a no-op. */
    EXPECT_EQ(uvbus_config_set_tls(config, nullptr), config);
    EXPECT_EQ(config->tls_enabled, 0);
#else
    /* Refusal must leave the config alone: a set tls_enabled would send the
     * transports into a TLS path whose functions all return
     * UVBUS_ERROR_NOT_IMPLEMENTED. */
    EXPECT_EQ(uvbus_config_set_tls(config, &tls), nullptr);
    EXPECT_EQ(config->tls_enabled, 0);
#endif

    uvbus_config_free(config);
}
/* Connecting an already-connected bus must not register a second endpoint.
 * It used to overwrite the transport's client block: the first endpoint was
 * leaked and every server send was delivered through both, so one send ran
 * the receive callback twice. INPROC keeps that observable without a libuv
 * handle that would hang the teardown when the test fails. */
TEST_F(UVBUSTest, ConnectTwiceDoesNotRegisterTwice) {
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    uvbus_config_t* server_config = uvbus_config_new();
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "inproc://double_connect");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* server = uvbus_server_new(server_config);
    uvbus_config_free(server_config);
    ASSERT_NE(server, nullptr);
    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);

    RecvProbe probe;
    uvbus_config_t* client_config = uvbus_config_new();
    uvbus_config_set_loop(client_config, &loop);
    uvbus_config_set_loop_registry(client_config, registry);
    uvbus_config_set_address(client_config, "inproc://double_connect");
    uvbus_config_set_transport(client_config, UVBUS_TRANSPORT_INPROC);
    uvbus_config_set_recv_callback(client_config, RecordRecv, &probe);
    uvbus_t* client = uvbus_client_new(client_config);
    uvbus_config_free(client_config);
    ASSERT_NE(client, nullptr);

    ASSERT_EQ(uvbus_connect(client), UVBUS_OK);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    EXPECT_EQ(uvbus_connect(client), UVBUS_OK);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);

    const char payload[] = "once";
    EXPECT_EQ(uvbus_send(server, reinterpret_cast<const uint8_t*>(payload),
                         sizeof(payload) - 1),
              UVBUS_OK);
    EXPECT_EQ(probe.calls, 1) << "one send reached the client more than once";

    uvbus_free(client);
    uvbus_free(server);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uvbus_loop_registry_free(registry);
}

/* uvbus_stop() is documented as "Stop listening", and the listener is not
 * unbound by it -- the transports have no unbind that keeps the bus. So a
 * following uvbus_listen() must resume admission, not try to bind the same
 * address a second time (which fails with ALREADY_EXISTS / EADDRINUSE).
 * This is the uvbus-level half of the uvrpc_server stop/start contract. */
TEST_F(UVBUSTest, ListenAfterStopResumesInsteadOfRebinding) {
    uvbus_loop_registry_t* registry = uvbus_loop_registry_new();
    ASSERT_NE(registry, nullptr);

    uvbus_config_t* config = uvbus_config_new();
    uvbus_config_set_loop(config, &loop);
    uvbus_config_set_loop_registry(config, registry);
    uvbus_config_set_address(config, "inproc://listen_resume");
    uvbus_config_set_transport(config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* server = uvbus_server_new(config);
    uvbus_config_free(config);
    ASSERT_NE(server, nullptr);

    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);
    uvbus_stop(server);
    EXPECT_EQ(uvbus_listen(server), UVBUS_OK);

    uvbus_free(server);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uvbus_loop_registry_free(registry);
}
