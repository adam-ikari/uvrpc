# TLS

TLS 是 TCP 传输的**可选**特性。默认构建不包含它，也不依赖任何 TLS 库。

## 构建

```bash
# mbedTLS 以 submodule 管理；这一步把它构建到 deps/mbedtls/build
UVRPC_WITH_TLS=1 ./scripts/setup_deps.sh

cmake -S . -B build -DUVRPC_ENABLE_TLS=ON
cmake --build build -j
```

`-DUVRPC_ENABLE_TLS=OFF`（默认）时 TLS 代码整体不参与编译。

## 提供什么

- **仅 TCP。** IPC 是本机通信，UDP 需要的是 DTLS（另一种协议），都不在范围内。
- **仅双向（mTLS）。** 双方都出示证书、都验证对端。没有单向模式，也没有关闭验证的开关。
- **内存 PEM。** 库从不读取证书文件。

它提供传输加密与证书验证；不提供授权、重放防护、服务发现或证书签发——与库的其余部分同样的边界。

## API

```c
uvbus_tls_config_t tls = {
    .ca_pem      = ca_pem,       /* 验证对端所用的信任锚 */
    .cert_pem    = cert_pem,     /* 自己的证书链 */
    .key_pem     = key_pem,      /* 自己的私钥 */
    .server_name = "localhost",  /* 仅客户端：SNI 与主机名校验 */
};
uvrpc_config_set_tls(config, &tls);
```

三个 PEM 字段都必填。`server_name` 在客户端可选；为 NULL 时用地址里的主机名做校验。

这些字符串是**借用**的：必须活到 server/client 释放为止，因为握手发生在建立连接时，而不是设置配置时。

## 示例

```c
/* 服务端 */
uvrpc_config_t* scfg = uvrpc_config_new();
uvrpc_config_set_loop(scfg, &loop);
uvrpc_config_set_address(scfg, "tcp://127.0.0.1:5555");
uvrpc_config_set_tls(scfg, &server_tls);
uvrpc_server_t* server = uvrpc_server_create(scfg);

/* 客户端 */
uvrpc_config_t* ccfg = uvrpc_config_new();
uvrpc_config_set_loop(ccfg, &loop);
uvrpc_config_set_address(ccfg, "tcp://127.0.0.1:5555");
uvrpc_config_set_tls(ccfg, &client_tls);
uvrpc_client_t* client = uvrpc_client_create(ccfg);
```

## 验证

`tests/acceptance/tls_roundtrip.c` 覆盖：双向握手成功、不可信服务端被拒、不可信客户端被拒。CI 在普通、ASan、UBSan 构建中运行，另有 valgrind 变体。
