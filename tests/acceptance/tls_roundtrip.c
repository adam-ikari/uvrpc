/*
 * TLS over the TCP transport, end to end.
 *
 * Certificates are self-signed test fixtures embedded as PEM (the API takes
 * in-memory PEM only). Cases:
 *   1. one-way: the client verifies the server against its CA;
 *   2. wrong CA: the client must refuse to connect;
 *   3. mutual: the server requires a client certificate and the client sends
 *      one signed by the CA the server trusts.
 *
 * Built only when UVRPC_ENABLE_TLS is ON.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "uvrpc.h"
#include "free_port.h"

static const char SERVER_CERT[] = "-----BEGIN CERTIFICATE-----\n"
"MIIBkzCCATmgAwIBAgIUZ20yhYd+5+MrzsPs2XyqB+6b8JAwCgYIKoZIzj0EAwIw\n"
"FDESMBAGA1UEAwwJbG9jYWxob3N0MB4XDTI2MTIxMTA2MDY1MloXDTM2MTIwODA2\n"
"MDY1MlowFDESMBAGA1UEAwwJbG9jYWxob3N0MFkwEwYHKoZIzj0CAQYIKoZIzj0D\n"
"AQcDQgAEdwf4NDtpeJUzNUVdVwGuPTwVfAF9PklAce9DT4vYv44aP8j/3MTNbFZP\n"
"gWvUBIoZhebFdFyYmy/7TDgR2MaU6aNpMGcwHQYDVR0OBBYEFBuSDW7Lc+d4LHFi\n"
"0xLG2WmBv/LzMB8GA1UdIwQYMBaAFBuSDW7Lc+d4LHFi0xLG2WmBv/LzMA8GA1Ud\n"
"EwEB/wQFMAMBAf8wFAYDVR0RBA0wC4IJbG9jYWxob3N0MAoGCCqGSM49BAMCA0gA\n"
"MEUCIQDuDrocpaqTlAKdI3LanhprOPJXmrN9iHgDlt00auH+3AIgOcSzslxLrOwm\n"
"squ8FfKmJ557mQLM7O3NQ2K8W8DNcVk=\n"
"-----END CERTIFICATE-----\n";
static const char SERVER_KEY[] = "-----BEGIN PRIVATE KEY-----\n"
"MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgh6VYMvZ3Dpc30cPn\n"
"iBvES4nkggSljdeNoutSoVvw9oehRANCAAR3B/g0O2l4lTM1RV1XAa49PBV8AX0+\n"
"SUBx70NPi9i/jho/yP/cxM1sVk+Ba9QEihmF5sV0XJibL/tMOBHYxpTp\n"
"-----END PRIVATE KEY-----\n";
static const char CLIENT_CERT[] = "-----BEGIN CERTIFICATE-----\n"
"MIIBlDCCATmgAwIBAgIURVf8xOPHfjoBPfCvlqz82BNr25owCgYIKoZIzj0EAwIw\n"
"FDESMBAGA1UEAwwJbG9jYWxob3N0MB4XDTI2MTIxMTA2MDY1MloXDTM2MTIwODA2\n"
"MDY1MlowFDESMBAGA1UEAwwJbG9jYWxob3N0MFkwEwYHKoZIzj0CAQYIKoZIzj0D\n"
"AQcDQgAET2ytpb7H8Fo1TMeyB7UftFXC7rJcfytsv2kZRWYFS3dCNF/fo343LTIM\n"
"ugmU3Pxpml/ta/51g6+gXRiX4MJe6aNpMGcwHQYDVR0OBBYEFMQJSLQp63MNawWU\n"
"rTGs/KubZP3jMB8GA1UdIwQYMBaAFMQJSLQp63MNawWUrTGs/KubZP3jMA8GA1Ud\n"
"EwEB/wQFMAMBAf8wFAYDVR0RBA0wC4IJbG9jYWxob3N0MAoGCCqGSM49BAMCA0kA\n"
"MEYCIQChCIuKMe/eJiqRD3lYtYYulvnWJm8july/TCeoos3BVwIhAMOkJ15TObDK\n"
"J7VG/8dMvb5/bcNlKJSShB9UhXB9vs+D\n"
"-----END CERTIFICATE-----\n";
static const char CLIENT_KEY[] = "-----BEGIN PRIVATE KEY-----\n"
"MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgBgvR56bdHKeU7hji\n"
"wsyZqgxYV/cyVjNMP3wjOspOcK+hRANCAARPbK2lvsfwWjVMx7IHtR+0VcLuslx/\n"
"K2y/aRlFZgVLd0I0X9+jfjctMgy6CZTc/GmaX+1r/nWDr6BdGJfgwl7p\n"
"-----END PRIVATE KEY-----\n";
static const char WRONG_CA[] = "-----BEGIN CERTIFICATE-----\n"
"MIIBkjCCATmgAwIBAgIUOJkIJb5Qo9slCM1PVFmnHoqYGagwCgYIKoZIzj0EAwIw\n"
"FDESMBAGA1UEAwwJbG9jYWxob3N0MB4XDTI2MTIxMTA2MDY1MloXDTM2MTIwODA2\n"
"MDY1MlowFDESMBAGA1UEAwwJbG9jYWxob3N0MFkwEwYHKoZIzj0CAQYIKoZIzj0D\n"
"AQcDQgAEciS/9ERdwPaNhlm6+XBx3yZMvIxMxeJPEmL/JzWU2W0xB4cIehAjkdQ8\n"
"7qNdT2Qo1TltA+3ziaisg8LdgplSZqNpMGcwHQYDVR0OBBYEFIDWMHKwhk/gA5Vu\n"
"F72SBnL+nR6qMB8GA1UdIwQYMBaAFIDWMHKwhk/gA5VuF72SBnL+nR6qMA8GA1Ud\n"
"EwEB/wQFMAMBAf8wFAYDVR0RBA0wC4IJbG9jYWxob3N0MAoGCCqGSM49BAMCA0cA\n"
"MEQCICNgEbETo3A1tRT5ntnLqZP/nOB4t5GKuOc+usN2JQaEAiBtRUsTzAM6tkZp\n"
"vy3k4lIU49sZffy8+P8oZpUWriHqHg==\n"
"-----END CERTIFICATE-----\n";

static const char WRONG_CA_KEY[] = "-----BEGIN PRIVATE KEY-----\n"
"MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgBcQ95eP8FMGkzBZ3\n"
"wFr/AWBMsE2NfptMsen4X1toVvOhRANCAARyJL/0RF3A9o2GWbr5cHHfJky8jEzF\n"
"4k8SYv8nNZTZbTEHhwh6ECOR1Dzuo11PZCjVOW0D7fOJqKyDwt2CmVJm\n"
"-----END PRIVATE KEY-----\n";

/* Not a certificate: exercises the init-failure path, which must release the
 * mbedTLS contexts it already created. */
static const char BAD_PEM[] =
    "-----BEGIN CERTIFICATE-----\nnot a certificate\n-----END CERTIFICATE-----\n";

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void pump(uv_loop_t* loop, int turns) {
    for (int i = 0; i < turns; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(2000);
    }
}

static int echo_calls;
static void echo_handler(uvrpc_request_t* req, void* ctx) {
    (void)ctx;
    echo_calls++;
    uvrpc_request_send_response(req, UVRPC_OK, req->params, req->params_size);
    uvrpc_request_free(req);
}

static int responses;
static int response_status;
static void on_response(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    responses++;
    response_status = resp->status;
}

static int connect_done;
static int connect_status;
static void on_connect(int status, void* ctx) {
    (void)ctx;
    connect_status = status;
    connect_done = 1;
}

/* Separate state for the post-refusal recovery client: a late callback from
 * the refused client must not be mistaken for the recovery one's. */
static int recovery_done;
static int recovery_status;
static int recovery_responses;
static int recovery_response_status;

static void on_recovery_connect(int status, void* ctx) {
    (void)ctx;
    recovery_status = status;
    recovery_done = 1;
}

static void on_recovery_response(uvrpc_response_t* resp, void* ctx) {
    (void)ctx;
    recovery_responses++;
    recovery_response_status = resp->status;
}

/* One scenario on its own loop and port. */
static void run_case(const char* what, const uvbus_tls_config_t* server_tls,
                     const uvbus_tls_config_t* client_tls,
                     int expect_connect, int expect_call_ok,
                     const uvbus_tls_config_t* recovery_tls) {
    printf("[%s]\n", what);
    uv_loop_t loop;
    uv_loop_init(&loop);
    int port = acceptance_free_port();
    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);

    uvrpc_config_t* scfg = uvrpc_config_new();
    uvrpc_config_set_loop(scfg, &loop);
    uvrpc_config_set_address(scfg, address);
    uvrpc_config_set_transport(scfg, UVBUS_TRANSPORT_TCP);
    if (server_tls) uvrpc_config_set_tls(scfg, server_tls);
    uvrpc_server_t* server = uvrpc_server_create(scfg);
    uvrpc_config_free(scfg);
    check(server != NULL, "server created");
    if (!server) { uv_loop_close(&loop); return; }
    uvrpc_server_register(server, "echo", echo_handler, NULL);
    check(uvrpc_server_start(server) == UVRPC_OK, "server started");
    pump(&loop, 10);

    uvrpc_config_t* ccfg = uvrpc_config_new();
    uvrpc_config_set_loop(ccfg, &loop);
    uvrpc_config_set_address(ccfg, address);
    uvrpc_config_set_transport(ccfg, UVBUS_TRANSPORT_TCP);
    if (client_tls) uvrpc_config_set_tls(ccfg, client_tls);
    uvrpc_client_t* client = uvrpc_client_create(ccfg);
    uvrpc_config_free(ccfg);
    check(client != NULL, "client created");
    if (!client) { uvrpc_server_free(server); uv_loop_close(&loop); return; }

    connect_done = 0;
    connect_status = -1;
    int connect_rc = uvrpc_client_connect_with_callback(client, on_connect, NULL);
    for (int i = 0; i < 300 && !connect_done; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(2000);
    }
    int connected = connect_done && connect_status == 0;
    /* expect_connect: 1 = must connect, 0 = must be refused, -1 = either.
     * A client whose certificate the server rejects can still see a
     * successful connect in TLS 1.2 (it finishes before the server's alert
     * arrives); what must hold is that the call is never served. */
    if (expect_connect == 1) {
        check(connected, "connection established");
    } else if (expect_connect == 0) {
        /* Refused either synchronously (bad local TLS config) or through the
         * connect callback (peer rejected the handshake). */
        check(connect_rc != UVRPC_OK || (connect_done && !connected),
              "connection refused");
    }

    if (connected) {
        responses = 0;
        response_status = -1;
        echo_calls = 0;
        const char msg[] = "hello tls";
        int rc = uvrpc_client_call(client, "echo", (const uint8_t*)msg,
                                   sizeof(msg), on_response, NULL);
        if (expect_call_ok) {
            check(rc == UVRPC_OK, "call accepted");
        }
        for (int i = 0; i < 300 && responses == 0; i++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(2000);
        }
        if (expect_call_ok) {
            check(responses == 1 && response_status == UVRPC_OK, "call answered");
            check(echo_calls == 1, "handler ran");
        } else {
            check(responses == 0, "call not answered");
        }
    }

    /* The server's ledger must agree with what happened: one client after a
     * served call, none after a refusal. */
    int expected_count = expect_call_ok ? 1 : 0;
    check(uvrpc_server_get_client_count(server) == expected_count,
          expect_call_ok ? "server counts the served client"
                         : "server ledger is empty after a refusal");

    /* Release the first client before pumping for anything else. A late
     * connect callback can destroy it while the loop runs, so holding the
     * pointer past this point is a use-after-free (the caller must not touch
     * it after uvrpc_client_free()). */
    uvrpc_client_free(client);
    client = NULL;

    /* A refused peer must not wedge the server: a well-configured client
     * still gets served afterwards. It uses its own state so a late callback
     * from the first client cannot confuse the assertions. */
    if (!expect_call_ok && recovery_tls) {
        uvrpc_config_t* rcfg = uvrpc_config_new();
        uvrpc_config_set_loop(rcfg, &loop);
        uvrpc_config_set_address(rcfg, address);
        uvrpc_config_set_transport(rcfg, UVBUS_TRANSPORT_TCP);
        uvrpc_config_set_tls(rcfg, recovery_tls);
        uvrpc_client_t* recovery = uvrpc_client_create(rcfg);
        uvrpc_config_free(rcfg);
        check(recovery != NULL, "recovery client created");
        if (recovery) {
            recovery_done = 0;
            recovery_status = -1;
            uvrpc_client_connect_with_callback(recovery, on_recovery_connect, NULL);
            for (int i = 0; i < 300 && !recovery_done; i++) {
                uv_run(&loop, UV_RUN_NOWAIT);
                usleep(2000);
            }
            check(recovery_done && recovery_status == 0, "recovery client connected");
            recovery_responses = 0;
            recovery_response_status = -1;
            int rc = uvrpc_client_call(recovery, "echo", (const uint8_t*)"x", 1,
                                       on_recovery_response, NULL);
            check(rc == UVRPC_OK, "recovery call accepted");
            for (int i = 0; i < 300 && recovery_responses == 0; i++) {
                uv_run(&loop, UV_RUN_NOWAIT);
                usleep(2000);
            }
            check(recovery_responses == 1 && recovery_response_status == UVRPC_OK,
                  "server serves a good client after a refusal");
            uvrpc_client_free(recovery);
        }
    }
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    pump(&loop, 40);
    uv_loop_close(&loop);
}

/* The server going away must reach the client as a closed connection, not as
 * a call that is accepted and left to time out (see the brain page
 * a-client-must-be-told-its-connection-died). Over TLS the close arrives as a
 * close_notify or a raw EOF; both must end up in the same report. */
static void test_server_close_reported(const uvbus_tls_config_t* server_tls,
                                       const uvbus_tls_config_t* client_tls) {
    printf("[server close is reported]\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    int port = acceptance_free_port();
    char address[64];
    snprintf(address, sizeof(address), "tcp://127.0.0.1:%d", port);

    uvrpc_config_t* scfg = uvrpc_config_new();
    uvrpc_config_set_loop(scfg, &loop);
    uvrpc_config_set_address(scfg, address);
    uvrpc_config_set_tls(scfg, server_tls);
    uvrpc_server_t* server = uvrpc_server_create(scfg);
    uvrpc_config_free(scfg);
    uvrpc_server_register(server, "echo", echo_handler, NULL);
    uvrpc_server_start(server);

    uvrpc_config_t* ccfg = uvrpc_config_new();
    uvrpc_config_set_loop(ccfg, &loop);
    uvrpc_config_set_address(ccfg, address);
    uvrpc_config_set_tls(ccfg, client_tls);
    uvrpc_client_t* client = uvrpc_client_create(ccfg);
    uvrpc_config_free(ccfg);

    connect_done = 0;
    connect_status = -1;
    uvrpc_client_connect_with_callback(client, on_connect, NULL);
    for (int i = 0; i < 300 && !connect_done; i++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        usleep(2000);
    }
    check(connect_done && connect_status == 0, "mTLS connection established");

    /* Drop the whole server while the client stays connected. */
    uvrpc_server_stop(server);
    uvrpc_server_free(server);
    pump(&loop, 80);

    int32_t n = 1;
    int rc = uvrpc_client_call(client, "echo", (const uint8_t*)&n, sizeof(n),
                              on_response, NULL);
    check(rc == UVRPC_ERROR_NOT_CONNECTED,
          "a call after the server closed reports NOT_CONNECTED");

    uvrpc_client_free(client);
    pump(&loop, 40);
    uv_loop_close(&loop);
}

int main(void) {
    /* Mutual TLS: each side trusts the other's self-signed certificate. */
    uvbus_tls_config_t server = {0};
    server.cert_pem = SERVER_CERT;
    server.key_pem = SERVER_KEY;
    server.ca_pem = CLIENT_CERT;

    uvbus_tls_config_t client = {0};
    client.cert_pem = CLIENT_CERT;
    client.key_pem = CLIENT_KEY;
    client.ca_pem = SERVER_CERT;
    client.server_name = "localhost";

    /* The client cannot verify the server it dialed. */
    uvbus_tls_config_t client_wrong_ca = client;
    client_wrong_ca.ca_pem = WRONG_CA;

    /* The client presents a certificate the server does not trust. */
    uvbus_tls_config_t client_untrusted = client;
    client_untrusted.cert_pem = WRONG_CA;
    client_untrusted.key_pem = WRONG_CA_KEY;

    /* A local TLS setup failure must be refused and must not leak what init
     * already created (ASan checks the leak). */
    uvbus_tls_config_t client_bad_pem = client;
    client_bad_pem.cert_pem = BAD_PEM;

    /* Same on the server side: the failure happens when the connection is
     * accepted, so the client must end up refused rather than served. */
    uvbus_tls_config_t server_bad_pem = server;
    server_bad_pem.cert_pem = BAD_PEM;

    run_case("mutual TLS", &server, &client, 1, 1, NULL);
    run_case("bad client PEM is refused", &server, &client_bad_pem, 0, 0, NULL);
    run_case("bad server PEM is refused", &server_bad_pem, &client, -1, 0, NULL);
    run_case("untrusted server is refused", &server, &client_wrong_ca, 0, 0, &client);
    run_case("untrusted client is refused", &server, &client_untrusted, -1, 0, &client);
    test_server_close_reported(&server, &client);

    if (failures == 0) {
        printf("tls roundtrip: OK\n");
        return 0;
    }
    printf("tls roundtrip: %d failure(s)\n", failures);
    return 1;
}
