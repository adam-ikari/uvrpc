---
id: oneway-is-declared-not-inferred
title: "oneway 由方法上的 (oneway) 属性声明，不再从响应表名反推"
category: decision
status: active
tags: [codegen, dsl, oneway, api]
created: "2026-11-10T11:26:03"
updated: "2026-12-16T13:15:41"
---

<!-- compiled_truth -->
The oneway criterion changed from "the response table is named EmptyResponse" to the `(oneway)` attribute on the method declaration. The old rule hung protocol semantics on a table name: renaming meant changing the wire format, and the generator's line 227 already stripped `(xxx)` attributes from methods but only used (stream), so (oneway) was discarded and then re-inferred from the name.

Implementation points: uvrpcc.py reads `is_oneway = '(oneway)' in line` before stripping attributes (the same place as is_stream); flatcc does not accept undeclared custom attributes, so any schema that uses it must write `attribute "oneway";` (otherwise flatcc reports unknown attribute not declared). Every method in the repository that was previously judged oneway by name (log_service's Log/LogBatch/QuickLog, benchmark_server's Log, shop's Record) is now declared explicitly in its schema; benchmark.fbs's Echo(EmptyRequest):EmptyResponse never had a caller and its comment says it is a latency test, so it is treated as an ordinary request-response and no attribute was added.


## Timeline

- time: 2026-11-10T11:26:03
  kind: decision
  summary: "Created this page: oneway 由方法上的 (oneway) 属性声明，不再从响应表名反推"
  source: "tools/uvrpcc.py, schema/shop.fbs"
  affects: [oneway-is-declared-not-inferred]

- time: 2026-11-10T11:26:03
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "tools/uvrpcc.py, schema/*.fbs"
  affects: [oneway-is-declared-not-inferred]

- time: 2026-12-16T11:46:41
  kind: note
  summary: Translated page to English
  source: brain translation
  affects: [oneway-is-declared-not-inferred]

- time: 2026-12-16T13:15:41
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [oneway-is-declared-not-inferred]
