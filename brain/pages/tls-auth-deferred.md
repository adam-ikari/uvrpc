---
id: tls-auth-deferred
title: "TLS/auth 当前不纳入生产级差距"
category: decision
status: active
tags: [security, scope, roadmap]
created: "2026-11-23T21:37:51"
updated: "2026-12-16T13:29:20"
---

<!-- compiled_truth -->
## Current state (2026-12-11: mTLS mandatory, minimal capability)

The user asked for TLS, and **enabling TLS means mTLS is mandatory**. TLS is an optional compile-time feature; once enabled there is no one-way mode:

- Build option `UVRPC_ENABLE_TLS` (default OFF). When OFF, the default build depends on no TLS library.
- When ON it uses mbedTLS (a vendored submodule, artifacts under `deps/mbedtls/build`), and only on the **TCP** transport.
- API: `uvbus_config_set_tls()` / `uvrpc_config_set_tls()`, taking only **in-memory PEM**: `ca_pem`, `cert_pem`, `key_pem` are all required, plus an optional `server_name` (client SNI and hostname verification). No files are read; the PEMs must outlive the whole bus.
- Both sides present a certificate, and both verify the peer with `ca_pem` (`MBEDTLS_SSL_VERIFY_REQUIRED`).
- Gate: `tests/acceptance/tls_roundtrip.c` (registered only with TLS-ON): mTLS succeeds, an untrusted server is rejected, an untrusted client is rejected.

## Minimal-capability principle

UVRPC provides only a minimal TLS framework: mTLS encryption and certificate verification. Finer certificate policy (dedicated cases for expiry / hostname / revocation, rotation, issuance) is left to the user, and is not piled further into this library's test surface.

## Still out of scope for this library

Authentication/authorization, replay protection, service discovery, key rotation and management, certificate issuance (PKI). These remain the responsibility of an external gateway or the application layer.

## Evidence

- 2026-12-11: TLS-ON 216/216, TLS-OFF 215/215, valgrind reports no definite leaks.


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

- time: 2026-12-16T13:29:20
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [tls-auth-deferred]
