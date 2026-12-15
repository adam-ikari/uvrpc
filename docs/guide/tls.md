# TLS

TLS is an **optional** feature of the TCP transport. The default build does not
include it and does not depend on any TLS library.

## Build

```bash
# mbedTLS is vendored as a submodule; this builds it under deps/mbedtls/build
UVRPC_WITH_TLS=1 ./scripts/setup_deps.sh

cmake -S . -B build -DUVRPC_ENABLE_TLS=ON
cmake --build build -j
```

`-DUVRPC_ENABLE_TLS=OFF` (the default) compiles the TLS code out entirely.

## What it provides

- **TCP only.** IPC is local and UDP would need DTLS, which is a different
  protocol; neither is in scope.
- **Mutual TLS only.** Both peers present a certificate and both verify the
  other. There is no one-way mode and no switch to turn verification off.
- **In-memory PEM.** The library never reads certificate files.

It provides transport encryption and certificate verification. It does not
provide authorization, replay protection, service discovery, or certificate
issuance -- the same boundary the rest of the library keeps.

## API

```c
uvbus_tls_config_t tls = {
    .ca_pem      = ca_pem,       /* trust anchors to verify the peer against */
    .cert_pem    = cert_pem,     /* our certificate chain */
    .key_pem     = key_pem,      /* our private key */
    .server_name = "localhost",  /* client only: SNI + hostname check */
};
uvrpc_config_set_tls(config, &tls);
```

All three PEM fields are required. `server_name` is optional on the client; when
NULL the host from the address is used for the hostname check.

The strings are **borrowed**: they must stay valid until the server or client
is freed, because the handshake happens when the connection is made, not when
the configuration is set.

## Example

```c
/* server */
uvrpc_config_t* scfg = uvrpc_config_new();
uvrpc_config_set_loop(scfg, &loop);
uvrpc_config_set_address(scfg, "tcp://127.0.0.1:5555");
uvrpc_config_set_tls(scfg, &server_tls);
uvrpc_server_t* server = uvrpc_server_create(scfg);

/* client */
uvrpc_config_t* ccfg = uvrpc_config_new();
uvrpc_config_set_loop(ccfg, &loop);
uvrpc_config_set_address(ccfg, "tcp://127.0.0.1:5555");
uvrpc_config_set_tls(ccfg, &client_tls);
uvrpc_client_t* client = uvrpc_client_create(ccfg);
```

## Verification

`tests/acceptance/tls_roundtrip.c` covers a successful mutual handshake, an
untrusted server being refused, and an untrusted client being refused. The CI
runs it in plain, ASan and UBSan builds, plus a valgrind variant.
