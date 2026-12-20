# Brain Index

_Auto-generated. Last updated 2026-12-20T13:18:15.215Z._

- [a-client-must-be-told-its-connection-died](pages/a-client-must-be-told-its-connection-died.md) — category: decision | tags: [client, transport, uvbus, lifecycle, error-reporting] | ## Constraint
- [async-callback-lifetime-token](pages/async-callback-lifetime-token.md) — category: decision | tags: [libuv, lifetime, async, callback, refcount] | ## Constraint
- [blocking-await-runs-the-loop-inline](pages/blocking-await-runs-the-loop-inline.md) — category: decision | tags: [async, event-loop, libuv, memory-safety, transport-invariance] | ## Contract
- [broadcast-delivery-holds-references](pages/broadcast-delivery-holds-references.md) — category: decision | tags: [transport, inproc, sameloop, reentrancy, lifetime] | ## Constraint
- [build-distribution-breakage](pages/build-distribution-breakage.md) — category: decision | tags: [build, ci, submodules] | ## Root causes of the breakage (2026-09-28, slice 1)
- [callback-hold-refunded-on-synchronous-refusal](pages/callback-hold-refunded-on-synchronous-refusal.md) — category: decision | tags: [lifetime, refcount, async, client, uvbus] | ## Constraint
- [callback-must-not-lend-borrowed-storage](pages/callback-must-not-lend-borrowed-storage.md) — category: decision | tags: [libuv, transport, udp, lifetime, api-design, identity] | ## Constraint
- [case-insensitive-handler-registration](pages/case-insensitive-handler-registration.md) — category: decision | tags: [server, routing, correctness] | ## Defect and criterion
- [ci-full-archive-link-gate](pages/ci-full-archive-link-gate.md) — category: decision | tags: [ci, release, quality] | ## Blind spot and criterion
- [codegen-shape-matrix](pages/codegen-shape-matrix.md) — category: decision | tags: [codegen, dsl, flatcc, testing] | Generated templates branch by shape (scalar array / string vector / table array × request / response × _sync / _all / _any / batch); any bra
- [deadline-sweep-index](pages/deadline-sweep-index.md) — category: decision | tags: [client, timeout, performance] | ## Problem and criterion
- [embedded-handle-must-outlive-close](pages/embedded-handle-must-outlive-close.md) — category: decision | tags: [libuv, memory-safety, teardown, valgrind, transport] | ## Constraint
- [error-code-specificity](pages/error-code-specificity.md) — category: decision | tags: [diagnostics, api, error] | ## Problem and criterion
- [gateway-idmap-removed](pages/gateway-idmap-removed.md) — category: decision | tags: [gateway, dead-code, api] | ## 决定
- [grpc-comparison-benchmark](pages/grpc-comparison-benchmark.md) — category: decision | tags: [benchmark, grpc, methodology] | The conclusions and methodology on this page were fixed with the v0.1.1 release on 2026-11-25: tag `v0.1.1` points at `1b98fd0`, and the ass
- [inspection-saturation-2026-12](pages/inspection-saturation-2026-12.md) — category: reference | tags: [inspection, coverage, fuzz, valgrind, benchmark, mutation] | ## 结论
- [late-callback-needs-call-identity](pages/late-callback-needs-call-identity.md) — category: decision | tags: [lifetime, async, callback] | ## Constraint
- [loop-data-registry-over-global-hash](pages/loop-data-registry-over-global-hash.md) — category: decision | tags: [registry, transport, inproc] | INPROC and SAMELOOP are the transports that find a peer by name within one process. The name→endpoint state now lives in a **`uvbus_loop_reg
- [minimal-rpcframe-schema](pages/minimal-rpcframe-schema.md) — category: decision | tags: [protocol, schema, flatbuffers] | UVRPC's wire format is deliberately minimal: **one** `table RpcFrame` under `namespace uvrpc`, four fields, `root_type RpcFrame`.
- [nested-payload-needs-aligned-frame-start](pages/nested-payload-needs-aligned-frame-start.md) — category: decision | tags: [protocol, transport, alignment, flatbuffers] | ## Constraint (both layers required)
- [one-dist-dir-many-configs](pages/one-dist-dir-many-configs.md) — category: decision | tags: [build, ci, sanitizer, allocator] | ## Constraint
- [oneway-is-declared-not-inferred](pages/oneway-is-declared-not-inferred.md) — category: decision | tags: [codegen, dsl, oneway, api] | The oneway criterion changed from "the response table is named EmptyResponse" to the `(oneway)` attribute on the method declaration. The old
- [pending-buffer-as-concurrency-control](pages/pending-buffer-as-concurrency-control.md) — category: decision | tags: [concurrency, backpressure, client] | All rate limiting is a **synchronous return value**, not a wait queue. Because zero threads / zero locks ([[zero-threads-locks-globals]]) me
- [pending-ring-size-balance](pages/pending-ring-size-balance.md) — category: decision | tags: [memory, performance, ci] | ## Balance criterion
- [promise-handle-lifetime](pages/promise-handle-lifetime.md) — category: concept | tags: [libuv, promise, memory-safety, valgrind, testing] | ## Constraint
- [ring-buffer-over-uthash](pages/ring-buffer-over-uthash.md) — category: decision | tags: [performance, data-structure, client] | The client routes callbacks for in-flight requests by **direct array addressing**, not a hash table: `idx = msgid & (max_pending_callbacks -
- [server-client-accounting-needs-identity-removal](pages/server-client-accounting-needs-identity-removal.md) — category: decision | tags: [server, transport, uvbus, api-design, resource-accounting] | ## Constraint
- [server-stop-is-admission-not-unbind](pages/server-stop-is-admission-not-unbind.md) — category: decision | tags: [server, transport, api-design, protocol] | ## Constraint
- [sibling-transports-must-be-diffed](pages/sibling-transports-must-be-diffed.md) — category: decision | tags: [transport, uvbus, maintenance, review-process] | ## Constraint
- [test-port-probe-is-not-a-reservation](pages/test-port-probe-is-not-a-reservation.md) — category: concept | tags: [testing, flaky, ports, parallel] | ## Constraint
- [tls-auth-deferred](pages/tls-auth-deferred.md) — category: decision | tags: [security, scope, roadmap] | ## Current state (2026-12-11: mTLS mandatory, minimal capability)
- [uv-run-once-benchmark-methodology](pages/uv-run-once-benchmark-methodology.md) — category: concept | tags: [benchmark, measurement, methodology] | ## What these numbers measure
- [uvbus-transport-abstraction](pages/uvbus-transport-abstraction.md) — category: decision | tags: [transport, architecture, uvbus] | UVBus is uvrpc's transport layer: one `uvbus_t` bus object + **one 7-slot vtable**, implemented as peers by 5 transport drivers (tcp / udp /
- [uvrpc-tech-stack-lineage](pages/uvrpc-tech-stack-lineage.md) — category: decision | tags: [serialization, event-loop, lineage] | ## Lineage (every step backed by a commit, not memory)
- [valgrind-gtest-mimalloc-noise](pages/valgrind-gtest-mimalloc-noise.md) — category: concept | tags: [valgrind, gtest, mimalloc, testing] | ## 结论
- [zero-threads-locks-globals](pages/zero-threads-locks-globals.md) — category: concept | tags: [constraint, concurrency, architecture] | ## The rule (accurate version)
