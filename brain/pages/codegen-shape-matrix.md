---
id: codegen-shape-matrix
title: "代码生成器必须被每种形状实例化：schema 是测试夹具，不是示例"
category: decision
status: active
tags: [codegen, dsl, flatcc, testing]
created: "2026-11-10T11:25:44"
updated: "2026-12-16T12:52:48"
---

<!-- compiled_truth -->
Generated templates branch by shape (scalar array / string vector / table array × request / response × _sync / _all / _any / batch); any branch that no schema instantiates is just text that was written but never compiled. Both real incidents followed this pattern: the `[Table]` response (element struct not emitted, table vector received as uint8, accessor passed &item) and the "scalar vector response/request wider than 1 byte" (request used flatbuffers_uint8_vec_create copying only N bytes, response cast a raw pointer which only works little-endian), both of which existed for a long time while 200+ tests were green, because the tree only had kv.fbs (no arrays), strings.fbs ([string]) and table_arrays.fbs ([Table]) — not one non-ubyte scalar vector.

Rule: every new template shape branch must ship, in the same commit, a schema that compiles it plus a test; extend shapes via the "matrix table" in tests/schema/shapes.fbs (one table holding int32/double/bool scalar vectors, [string] and [Table] at once), and have the test cover _sync/_all/_any plus response_free/result_free/empty vectors on SAMELOOP. The criterion is not "the test passes" but "delete this branch's implementation and the test goes red".

Supporting: flatcc naming is decided by the element, so templates must use the field metadata from the parser (flatcc_type / flatcc_vec_type) rather than hard-coding: scalar vectors are flatbuffers_<T>_vec_t + _vec_at + <Table>_<field>_create; table vectors are {ns}_{T}_vec_t; string vectors are flatbuffers_string_vec_t. Derived metadata is added in RPCParser._parse_fields; field names/types appearing in schemas must not appear in template strings.


## Timeline

- time: 2026-11-10T11:25:44
  kind: decision
  summary: "Created this page: 代码生成器必须被每种形状实例化：schema 是测试夹具，不是示例"
  source: "tools/uvrpcc.py, tests/schema/shapes.fbs, tests/generated_shapes_test.c"
  affects: [codegen-shape-matrix]

- time: 2026-11-10T11:25:55
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "tools/uvrpcc.py, tools/templates/, tests/schema/shapes.fbs"
  affects: [codegen-shape-matrix]

- time: 2026-12-16T12:52:48
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [codegen-shape-matrix]
