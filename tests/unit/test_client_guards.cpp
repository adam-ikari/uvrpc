/*
 * Guard table for uvrpc_client_t: what a client refuses before it is
 * connected, in which order the checks run, and what a connected client does
 * with a frame that is not a response.
 */

#include <gtest/gtest.h>

#include <uv.h>

#include "uvbus.h"
#include "uvrpc.h"
#include "uvrpc_allocator.h"   /* uvrpc_free() for the decoded method copy */
#include "uvrpc_flatbuffers.h" /* encode/decode, to play a non-uvrpc peer */

namespace {

/* Batch response callback: registering one is what takes a pending slot. */
void UserCallback(uvrpc_response_t* resp, void* ctx) {
    (void)resp;
    (void)ctx;
}

class UVRPCClientGuardTest : public ::testing::Test {
protected:
    uv_loop_t loop;
    uvbus_loop_registry_t* registry = nullptr;
    uvrpc_client_t* client = nullptr;

    void SetUp() override {
        uv_loop_init(&loop);
        registry = uvbus_loop_registry_new();
        uvrpc_config_t* config = uvrpc_config_new();
        uvrpc_config_set_address(config, "inproc://client_guards");
        uvrpc_config_set_loop(config, &loop);
        uvrpc_config_set_loop_registry(config, registry);
        uvrpc_config_set_transport(config, UVBUS_TRANSPORT_INPROC);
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
        if (registry) {
            uvbus_loop_registry_free(registry);
        }
        EXPECT_EQ(0, uv_loop_close(&loop));
    }
};

}  // namespace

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

namespace {

/* A peer that speaks uvbus but not uvrpc: it answers the client's request
 * with a frame of the wrong kind, then with the genuine response. */
struct RawPeer {
    uvbus_t* server = nullptr;
    int received = 0;
    uint32_t msgid = 0;
};

void raw_peer_recv(const uint8_t* data, size_t size, void* client_ctx, void* server_ctx) {
    auto* peer = static_cast<RawPeer*>(server_ctx);
    peer->received++;

    char* method = nullptr;
    const uint8_t* params = nullptr;
    size_t params_size = 0;
    uvrpc_decode_request(data, size, &peer->msgid, &method, &params, &params_size);
    if (method) {
        uvrpc_free(method);
    }

    /* First a REQUEST frame: a client only ever expects responses and has to
     * ignore it. Then the real response for the msgid the client chose. */
    uint8_t* frame = nullptr;
    size_t frame_size = 0;
    if (uvrpc_encode_request(peer->msgid, "bogus", nullptr, 0, &frame, &frame_size) ==
        UVRPC_OK) {
        uvbus_send_to(peer->server, frame, frame_size, client_ctx);
        free(frame); /* FlatCC owns the encode output; free() is the release */
    }
    if (uvrpc_encode_response(peer->msgid, (const uint8_t*)"ok", 2, &frame,
                              &frame_size) == UVRPC_OK) {
        uvbus_send_to(peer->server, frame, frame_size, client_ctx);
        free(frame);
    }
}

struct CallCapture {
    int calls = 0;
    size_t last_result_size = 0;
};

void capture_response(uvrpc_response_t* resp, void* ctx) {
    auto* capture = static_cast<CallCapture*>(ctx);
    capture->calls++;
    capture->last_result_size = resp ? resp->result_size : 0;
    uvrpc_response_free(resp);
}

/* ConnectWithCallback is the way to "run something once connected" (see
 * docs/api/index.md). On a client that is already connected it returned
 * UVRPC_OK without ever running the callback, so a caller that did the natural
 * thing -- check the return, then wait for the report -- waited for a callback
 * that could not come. The report has to happen either way. */
TEST_F(UVRPCClientGuardTest, ConnectWithCallbackOnAConnectedClientStillReports) {
    uvbus_config_t* server_config = uvbus_config_new();
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "inproc://client_guards");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* server = uvbus_server_new(server_config);
    uvbus_config_free(server_config);
    ASSERT_NE(server, nullptr);
    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);

    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);

    struct ConnectProbe {
        int calls = 0;
        int status = -1;
    } probe;

    auto record_connect = [](int status, void* ctx) {
        auto* p = static_cast<ConnectProbe*>(ctx);
        p->calls++;
        p->status = status;
    };

    EXPECT_EQ(uvrpc_client_connect_with_callback(client, record_connect, &probe),
              UVRPC_OK);
    EXPECT_EQ(probe.calls, 1)
        << "the callback of an already-connected connect never ran";
    EXPECT_EQ(probe.status, 0);

    uvbus_free(server);
}

/* A batch element with no method name is refused, not encoded.
 *
 * The batch checks that the arrays are non-NULL, but each element went
 * straight to uvrpc_encode_request(), which builds the method string with
 * strlen() -- a NULL method was a segfault in the caller's process, not an
 * error return. The single-call entry points check the method; the batch has
 * to give the same answer for the same bad argument. */
TEST_F(UVRPCClientGuardTest, BatchRefusesANullMethodName) {
    uvbus_config_t* server_config = uvbus_config_new();
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "inproc://client_guards");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* server = uvbus_server_new(server_config);
    uvbus_config_free(server_config);
    ASSERT_NE(server, nullptr);
    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);
    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);

    const char* methods[] = {nullptr};
    const uint8_t* params[] = {nullptr};
    size_t sizes[] = {0};
    uvrpc_callback_t callbacks[] = {nullptr};
    void* contexts[] = {nullptr};

    EXPECT_EQ(uvrpc_client_call_batch(client, methods, params, sizes, callbacks,
                                      contexts, 1),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(uvrpc_client_get_pending_count(client), 0);

    uvbus_free(server);
}

/* A size without a buffer is refused, not silently dropped.
 *
 * The encoders wrote the payload vector only when the pointer was non-NULL,
 * so NULL with size 4 produced a valid empty frame and UVRPC_OK: the caller
 * was told its four bytes went out when nothing did. The same rule uvbus_send
 * applies to its payload ("bytes to hand over, and how many") has to hold one
 * layer down. */
TEST_F(UVRPCClientGuardTest, EncodersRefuseASizeWithoutABuffer) {
    uint8_t* data = nullptr;
    size_t size = 0;

    int rc = uvrpc_encode_request(1, "m", nullptr, 4, &data, &size);
    EXPECT_EQ(rc, UVRPC_ERROR_INVALID_PARAM);
    uvrpc_free_encoded(data);
    data = nullptr;

    rc = uvrpc_encode_response(1, nullptr, 4, &data, &size);
    EXPECT_EQ(rc, UVRPC_ERROR_INVALID_PARAM);
    uvrpc_free_encoded(data);
    data = nullptr;

    rc = uvrpc_encode_response_more(1, nullptr, 4, &data, &size);
    EXPECT_EQ(rc, UVRPC_ERROR_INVALID_PARAM);
    uvrpc_free_encoded(data);
    data = nullptr;
}

/* Every refusal clears the outputs, not just the flatcc finalize failure the
 * OOM test pins. A caller that releases the buffer on a non-OK return must not
 * be handed a stale pointer from before the call. */
TEST_F(UVRPCClientGuardTest, EncodersClearOutputsWhenTheyRefuse) {
    uint8_t* data = (uint8_t*)0x1;
    size_t size = 123;

    EXPECT_EQ(uvrpc_encode_request(1, "m", nullptr, 4, &data, &size),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(data, nullptr);
    EXPECT_EQ(size, 0u);

    data = (uint8_t*)0x1;
    size = 123;
    EXPECT_EQ(uvrpc_encode_response(1, nullptr, 4, &data, &size),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(data, nullptr);
    EXPECT_EQ(size, 0u);

    /* The surviving output pointer is cleared even when its partner is NULL,
     * i.e. the refusal happens in the preamble itself. */
    data = (uint8_t*)0x1;
    EXPECT_EQ(uvrpc_encode_request(1, "m", nullptr, 0, &data, nullptr),
              UVRPC_ERROR_INVALID_PARAM);
    EXPECT_EQ(data, nullptr);
}

/* decode_response writes both outputs on success, exactly as decode_request
 * does. A response frame with no data vector used to leave the caller's values
 * untouched, so a caller that did not pre-initialize them read stack garbage as
 * the result pointer and length. */
TEST_F(UVRPCClientGuardTest, DecodeResponseClearsOutputsWhenTheFrameHasNoData) {
    uint8_t* frame = nullptr;
    size_t frame_size = 0;
    ASSERT_EQ(uvrpc_encode_response(7, nullptr, 0, &frame, &frame_size),
              UVRPC_OK);

    uint32_t msgid = 0;
    const uint8_t* result = (const uint8_t*)0x1;
    size_t result_size = 123;
    EXPECT_EQ(uvrpc_decode_response(frame, frame_size, &msgid, &result,
                                    &result_size),
              UVRPC_OK);
    EXPECT_EQ(msgid, 7u);
    EXPECT_EQ(result, nullptr);
    EXPECT_EQ(result_size, 0u);

    uvrpc_free_encoded(frame);
}

/* The client's receive path is a response parser: anything else arriving on
 * the connection is not its business. If the frame-type guard were missing,
 * a REQUEST frame would be decoded as a response, match the pending slot by
 * msgid and hand the caller an empty result -- and the genuine response
 * would then find no slot at all. */
TEST_F(UVRPCClientGuardTest, IgnoresAFrameThatIsNotAResponse) {
    RawPeer peer;
    uvbus_config_t* server_config = uvbus_config_new();
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "inproc://client_guards");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_INPROC);
    uvbus_config_set_recv_callback(server_config, raw_peer_recv, &peer);
    peer.server = uvbus_server_new(server_config);
    uvbus_config_free(server_config);
    ASSERT_NE(peer.server, nullptr);
    ASSERT_EQ(uvbus_listen(peer.server), UVBUS_OK);

    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);

    CallCapture capture;
    ASSERT_EQ(uvrpc_client_call(client, "nobody", nullptr, 0, capture_response,
                                &capture),
              UVRPC_OK);

    for (int i = 0; i < 100 && capture.calls == 0; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
    }

    EXPECT_EQ(peer.received, 1);
    ASSERT_EQ(capture.calls, 1);
    EXPECT_EQ(capture.last_result_size, 2);

    uvbus_free(peer.server);
}

}  // namespace

/* The concurrency quota counts registered callbacks, not frames: an entry
 * with callbacks[i] == NULL takes no slot (the single-call rule: "oneway
 * requests take no slot"). The batch checked `count` instead, so a batch of
 * 5 callback entries plus 5 fire-and-forget ones was refused at
 * max_concurrent = 5 even though only 5 slots were needed. */
TEST_F(UVRPCClientGuardTest, BatchQuotaCountsOnlyEntriesWithCallbacks) {
    uvbus_config_t* server_config = uvbus_config_new();
    uvbus_config_set_loop(server_config, &loop);
    uvbus_config_set_loop_registry(server_config, registry);
    uvbus_config_set_address(server_config, "inproc://client_guards");
    uvbus_config_set_transport(server_config, UVBUS_TRANSPORT_INPROC);
    uvbus_t* server = uvbus_server_new(server_config);
    uvbus_config_free(server_config);
    ASSERT_NE(server, nullptr);
    ASSERT_EQ(uvbus_listen(server), UVBUS_OK);
    ASSERT_EQ(uvrpc_client_connect(client), UVRPC_OK);
    ASSERT_EQ(uvrpc_client_set_max_concurrent(client, 5), UVRPC_OK);

    const char* methods[10];
    const uint8_t* params[10];
    size_t sizes[10];
    uvrpc_callback_t callbacks[10];
    void* contexts[10];
    for (int i = 0; i < 10; i++) {
        methods[i] = "m";
        params[i] = nullptr;
        sizes[i] = 0;
        callbacks[i] = i < 5 ? UserCallback : nullptr;
        contexts[i] = nullptr;
    }

    /* The five with callbacks take five slots -- exactly the quota. The other
     * five take none, so the batch fits. */
    EXPECT_EQ(uvrpc_client_call_batch(client, methods, params, sizes, callbacks,
                                      contexts, 10),
              UVRPC_OK)
        << "fire-and-forget entries were counted against the callback quota";
    EXPECT_EQ(uvrpc_client_get_pending_count(client), 5);

    uvbus_free(server);
}
