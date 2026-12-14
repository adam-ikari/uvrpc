---
id: tls-auth-deferred
title: "TLS/auth 当前不纳入生产级差距"
category: decision
status: active
tags: [security, scope, roadmap]
created: "2026-11-23T21:37:51"
updated: "2026-12-11T16:47:28"
---

<!-- compiled_truth -->
## 现状（2026-12-11，mTLS 强制，最小能力）

用户要求加 TLS，且**开启 TLS 就必须使用 mTLS**。TLS 是可选编译特性，一旦启用没有单向模式：

- 构建选项 `UVRPC_ENABLE_TLS`（默认 OFF）。OFF 时默认构建不依赖任何 TLS 库。
- ON 时用 mbedTLS（vendored submodule，产物 `deps/mbedtls/build`），只作用于 **TCP** 传输。
- API：`uvbus_config_set_tls()` / `uvrpc_config_set_tls()`，只收**内存 PEM**：`ca_pem`、`cert_pem`、`key_pem` 三者必填，另可给 `server_name`（客户端 SNI 与主机名校验）。不读文件；PEM 寿命需覆盖 bus 整个生命周期。
- 双方都出示证书，双方都用 `ca_pem` 验证对端（`MBEDTLS_SSL_VERIFY_REQUIRED`）。
- 门禁：`tests/acceptance/tls_roundtrip.c`（仅 TLS-ON 注册）：mTLS 成功、不可信服务端被拒、不可信客户端被拒。

## 最小能力原则

UVRPC 只提供最小的 TLS 框架：mTLS 加密与证书验证。更细的证书策略（过期/主机名/吊销的专门用例、轮换、签发）由使用者按需实现，不继续堆进本库的测试面。

## 仍然不属本库

认证/授权、重放防护、服务发现、密钥轮换与管理、证书签发（PKI）。这些依旧由外部网关或应用层提供。

## 证据

- 2026-12-11：TLS-ON 216/216，TLS-OFF 215/215，valgrind 无 definite 泄漏。


## Timeline

- time: 2026-11-23T21:37:51
  kind: decision
  summary: "Created this page: TLS/auth 当前不纳入生产级差距"
  source: user decision 2026-11-23
  affects: [tls-auth-deferred]

- time: 2026-11-23T21:37:51
  kind: decision
  summary: "用户明确当前不考虑 TLS/auth，生产就绪评估不再把安全边界列为差距"
  source: user decision 2026-11-23
  affects: [tls-auth-deferred]

- time: 2026-11-24T07:46:25
  kind: decision
  summary: "TLS/auth are gateway-layer responsibilities; uvrpc is a low-level library, not out-of-box"
  source: user decision 2026-11-24
  affects: [tls-auth-deferred]

- time: 2026-11-24T07:46:25
  kind: decision
  summary: "User reaffirmed: TLS/auth are gateway-layer work; uvrpc is not an out-of-box framework, so these are non-goals rather than deferred production gaps"
  source: user decision 2026-11-24
  affects: [tls-auth-deferred]

- time: 2026-12-11T14:22:26
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "用户需求变更 2026-12-11：添加 TLS"
  affects: [tls-auth-deferred]

- time: 2026-12-11T14:22:26
  kind: reversal
  summary: "用户要求加 TLS。改为可选编译特性 UVRPC_ENABLE_TLS（默认 OFF），mbedTLS + 内存 PEM，仅 TCP，支持单向与可选 mTLS。认证/重放防护/服务发现仍不属本库。"
  source: "用户需求变更 2026-12-11"
  affects: [tls-auth-deferred]

- time: 2026-12-11T15:01:10
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "用户要求 2026-12-11：UVRPC_ENABLE_TLS 必须使用 mTLS"
  affects: [tls-auth-deferred]

- time: 2026-12-11T15:01:10
  kind: reversal
  summary: "用户要求 TLS 必须使用 mTLS：去掉单向模式与 verify_peer/require_client_cert 开关，ca/cert/key 三者必填，双向强制验证。"
  source: "用户要求 2026-12-11"
  affects: [tls-auth-deferred]

- time: 2026-12-11T16:47:28
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "用户要求 2026-12-11：最小能力，扩展交给使用者"
  affects: [tls-auth-deferred]

- time: 2026-12-11T16:47:28
  kind: decision
  summary: "范围收敛：TLS 只保留最小 mTLS 框架；过期证书、主机名等更细的证书策略与负向测试交给使用者实现，不再扩展本库测试面。"
  source: "用户 2026-12-11"
  affects: [tls-auth-deferred]
