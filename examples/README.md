# UVRPC 示例程序

本目录是 UVRPC 的示例源码。**只有被 CMake 注册的示例才会出现在 `dist/bin/`** ——
下面每一节列出的都是当前真正能构建、能运行的；63 个源文件里唯一的例外是
`rpc_user_impl.c`（故意没有 `main`，见下方"唯一没有二进制的示例"一节），其余全部有构建目标。

## 构建与运行

```bash
./scripts/setup_deps.sh          # 首次：拉取并构建 vendored 依赖
cmake -S . -B build -DUVRPC_BUILD_EXAMPLES=ON
cmake --build build -j$(nproc)
./dist/bin/<示例名>
```

示例全部静态链接 `libuvrpc`，不需要额外的运行期环境。

## 基础 RPC

| 示例 | 说明 |
| --- | --- |
| `simple_server.c` / `simple_client.c` | 最小的一对服务器与客户端，跑通一次请求-响应 |
| `test_oneway.c` | oneway（不等待响应）方法的调用方式 |
| `msgid_demo.c` | msgid 的生成与请求匹配 |

```bash
# 终端 1
./dist/bin/simple_server
# 终端 2
./dist/bin/simple_client
```

## 一个完整的应用：KV 服务

`schema/kv.fbs` 定义 `Put` / `Get` / `Delete` 三个方法，`kv_server.c` 实现处理器，
`kv_client.c` 是调用方。这是按真实项目的方式组织的：自己的 schema、生成绑定、服务端与
客户端分别编译，而不是把一次调用塞进一个 demo。

```bash
# 终端 1
./dist/bin/kv_server                       # 默认 tcp://127.0.0.1:5555
# 终端 2
./dist/bin/kv_client
```

客户端会依次验证写入、读回、缺失键、删除、重复删除和被拒调用，**任一条不符就以非零退出**，
所以它既是示例也是冒烟测试（`ctest -R generated_api` 跑的是同一套绑定，走 SAMELOOP 单进程）。

两个要点值得照抄：

- 生成绑定的 `create_client()` **只发起连接、不等待完成**；连接结果来自回调，同步调用在连接
  未完成时会返回 `NOT_CONNECTED`。示例里显式泵循环等回调，而不是假设连上了。
- `*_sync()` 返回的字符串字段是**副本**，调用方负责用生成的
  `uvrpc_kvservice_<Method>_response_free()` 释放；直接调用 `uvrpc_client_call()` 时，回调
  收到的数据只在回调期间有效，要留存必须自己复制。

## 两个服务、两个进程：库存 + 审计

`schema/shop.fbs` 把 `InventoryService` 与 `ShopAuditService` 写在同一份 schema 里，构建却
产出两个独立进程：`shop_inventory_server` 与 `shop_audit_server`，各自监听自己的端口，彼此
不共享代码，只共享这份 schema。

```bash
./dist/bin/shop_inventory_server tcp://127.0.0.1:7101 &
./dist/bin/shop_audit_server    tcp://127.0.0.1:7102 &
./dist/bin/shop_client
```

`shop_client` 依次验证：查询库存、预留成功并扣减、预留被拒、售罄 SKU、两次"预留 + 审计写入"，
以及审计查询返回的表数组与 `limit` 语义。**任一条不符即以非零退出**，所以它同时是端到端冒烟测试。

三个要点：

- **业务拒绝不是 RPC 错误**：库存不足时 `Reserve` 返回 `UVRPC_OK` 且 `ok=false`，剩余数量不变。
  把"没库存"编码成传输层错误，调用方就分不清"服务不可达"和"业务说不"。
- **编排放在调用方**：处理器运行在服务端自己的事件循环上，请求对象还活在分发栈里，处理器既不能
  挂起等另一个服务、也无法在返回后补发响应。需要跨服务组合时，由调用方在自己的循环里先后调用
  两个服务（`shop_client` 就是这么做的）。
- **查询结果是表数组**：`HistoryResponse.items` 是 `[HistoryItem]`，`*_sync()` 逐元素复制、
  连元素里的字符串一起复制，返回后仍可读，释放用
  `uvrpc_shopauditservice_History_response_free()`。

绑定层面由 `ctest -R generated_table_array` 守护：SAMELOOP 单进程，覆盖 `_sync` / `_all` /
`_any` 三条复制路径与各自的释放函数。

这个例子的端到端讲解（含业务拒绝 vs RPC 错误、编排放在调用方、以及刻意不做的服务发现/TLS）
见 [Two Services, Two Processes](/guide/microservice-example)（[中文](/zh/guide/microservice-example)）。

## 传输协议

每个示例把地址换成 `tcp://` / `udp://` / `ipc://` / `inproc://` / `sameloop://` 即可切换传输。

| 示例 | 说明 |
| --- | --- |
| `udp_rpc_demo.c` | UDP：无连接、可丢包 |
| `sameloop_rpc_demo.c` | SAMELOOP：同 loop 内的零锁快路径 |
| `simple_inproc.c` | INPROC：同 loop 内的命名端点 |
| `uvbus_demo.c` | 直接用 UVBus 传输层，不经过 RPC 层 |

## 流式响应

| 示例 | 说明 |
| --- | --- |
| `streaming_demo.c` | 服务端用 `uvrpc_request_send_response_more()` 连发多帧，客户端用 `uvrpc_response_is_stream_more()` / `..._is_stream_end()` 判断结束 |

## 微服务组合

| 示例 | 说明 |
| --- | --- |
| `minimal_gateway.c` | 最小的服务组合：frontend 的 handler 内调用 backend，再回包给客户端 |

```bash
./dist/bin/minimal_gateway
# client: quad(10) call rc=0
# frontend: quad(10) forwarded -> double(10) = 20 -> reply 40
# gateway: quad(10) -> 40 (expected 40) OK
```

两个服务与两个客户端共用一个 loop，无线程无锁。要点在于 handler
内可以发起并等待 RPC：`uvrpc_request_t` 是派发函数的栈对象，不能存起来
异步回包，所以同步等待是组合调用的可行方式。

## 异步与并发

| 示例 | 说明 |
| --- | --- |
| `async_await_demo.c` | 异步回调 |
| `async_chain_demo.c` | 链式调用 |
| `concurrent_demo.c` | 多客户端并发 |
| `primitives_demo.c` | `uvrpc_primitives.h` 的 promise / 组合子 |

Promise 组合子另有独立测试目标：`test_promise_basic`、`test_promise_combinators`、
`test_promise_race_simple`、`test_promise_race_only`、`test_promise_race_debug`、
`test_primitives_simple`。异步原语（`uvasync.h`）的例子是 `uvasync_demo`、
`uvasync_minimal_test`。

## 事件循环

| 示例 | 说明 |
| --- | --- |
| `loop_injection_example.c` | 把自己的 `uv_loop_t` 注入 UVRPC，支持多实例共享或不共享 loop |
| `test_sameloop.c` | SAMELOOP 基本往返 |
| `test_sameloop_multiclient.c` | 同一 loop 上多个客户端 |
| `test_sameloop_recursion.c` / `test_sameloop_stress.c` | 递归调用与压力场景 |

> **用 INPROC / SAMELOOP 需要创建注册表**：`uvbus_loop_registry_new()` 得到一个
> `uvbus_loop_registry_t*`，用 `uvrpc_config_set_loop_registry()` 传给**每一个需要互相
> 通信的 config**，用完 `uvbus_loop_registry_free()` 释放。框架不在 loop 上留任何状态，
> 所以 `uv_loop_t loop = {0};` 与否都不再影响这两个传输。详见
> [Architecture](/architecture/)。

## FlatBuffers / RPC DSL

| 示例 | 说明 |
| --- | --- |
| `flatbuffers_simple_demo.c` | FlatBuffers 入门 |
| `rpc_dsl_demo.c` | 用 `tools/uvrpcc.py` 生成的类型安全 RPC API |
| `gateway_demo.c` | 把 UVRPC 当消息网关 |
| `debug_test.c` | 调试辅助 |

## 内存分配器

`allocator_demo.c` 演示 `uvrpc_alloc()` / `uvrpc_free()`。

分配器只有编译期两个选项：`system` 与 `mimalloc`（默认）。曾经存在的第三个 `custom`
连同它的可插拔函数指针表已在 2026-10-01 删除（`687418f`）—— 那张表曾是本仓库"零可变全局"
约束下唯一被容忍的例外，删除时除一处自引用外没有任何代码调用它。

因此"flatcc 的帧缓冲区只能用 `free()` 释放"这条边界**没有任何测试守着**，只能靠结构：
跨堆释放在这里是静默的 —— 实测 mimalloc 构建下 `mi_free()` 作用在 `malloc()` 返回的指针上
不报错、退出码 0，没有哪个构建配置能把它观测出来。库内部的释放点统一走
`uvrpc_free_encoded()`（`src/uvrpc_flatbuffers.h`，包一层 `free()`），改调用点时看它。

## UVBus（独立于 RPC 层）

| 示例 | 说明 |
| --- | --- |
| `uvbus_server_only.c` | 只起服务端 |
| `uvbus_client_only.c` | 只起客户端 |
| `uvbus_broadcast_test` / `uvbus_simple_test` / `uvbus_unit_tests` | 传输层测试（在 `tests/` 下构建） |

## 广播

RPC 层没有"发布-订阅"这种 API，广播是传输层能力：`uvbus_broadcast()`
（`include/uvbus.h`）。发布者不关心订阅者数量，订阅者可以随时进出；UDP 是它的典型用法。
参考实现见 `examples/scenario_4_broadcast_mode.c`（当前不在构建目标里，见下）。

## 场景演示与 uvbus 级示例

这 13 个此前没有构建目标，即"写完就再没人编译过"。它们能跑通，但没有输出说明；下面是它们
各自的用途。

| 示例 | 说明 |
| --- | --- |
| `scenario_1_simple_request_response.c` | 场景 1：最小请求-响应 |
| `scenario_2_streaming_data_transfer.c` | 场景 2：流式传输数据 |
| `scenario_3_oneway_logging.c` | 场景 3：oneway 发日志，不等响应 |
| `scenario_4_broadcast_mode.c` | 场景 4：广播模式 |
| `scenario_5_mixed_mode_api.c` | 场景 5：三种模式混用 |
| `stream_api_demo.c` / `simple_stream_dsl.c` | 流式 API 的两种写法 |
| `test_10_requests.c` | 连续 10 次请求 |
| `test_simple_server.c` | 只启服务器，配套单独的客户端 |
| `test_semaphore.c` / `test_semaphore2.c` | 信号量两种用法 |
| `uvbus_minimal_test.c` / `uvbus_standalone_test.c` / `uvbus_working_example.c` | uvbus 传输层脱离 uvrpc 单独使用 |

```bash
# 终端 1
./dist/bin/scenario_1_simple_request_response
# 终端 2
./dist/bin/simple_client
```

## 唯一没有二进制的示例

`rpc_user_impl.c` **故意没有 `main`** —— 它是"填入你的服务逻辑"的实现片段，不是可运行程序。
它的正确用法是连同生成的 `_server_stub.c` 一起编进你自己的可执行文件：

```bash
cc -I build/generated/rpc_api -I include my_main.c \
   build/generated/rpc_api/rpc_mathservice_server_stub.c \
   build/generated/rpc_api/rpc_mathservice_rpc_common.c \
   -o my_service dist/lib/libuvrpc.a -lpthread -lm -lrt -ldl
```

`multi_service_loop_reuse.c` 与 `rpc_dsl_usage_example.c` 就是活例子：它们各自实现了
`uvrpc_<service>_handle_request`，然后链接生成的 stub。

除此之外，`examples/` 下 63 个源文件全部产出 `dist/bin/` 二进制。

## 已修复的同类问题

历史上这里有 23 个。现已全部处理完，其中值得记录的：

- **13 个只是从未注册**，编译零错误，缺的是 `create_example_target(...)`
- `scenario_4_broadcast_mode.c` 的 `printf` 参数列表里误插了一行 `fflush(stdout);`，是语法错误，从未编译过
- `multi_service_loop_reuse.c`、`test_multi_services.c` 漂移于生成 API：`create_server` 增加了 registry 参数、`create_client` 增加了 connect callback
- `flatbuffers_demo.c` 需要 `rpc_example.fbs` 的 flatcc 读码器，而构建从未为它生成
- `rpc_dsl_usage_example.c` 混用了三套不一致的 API，包括 `rpc_register_all()` 和 `MathService_Add()` —— **这两个函数在生成器和模板里都不存在**，是照着从未实现的特性写的
- `stream_dsl_demo.c` 把 flatbuffers 读法写成了 C++ 成员访问（`chunk->chunk_id`）并用一个两边都不存在的类型 `StreamRequest_t`；flatcc 的 `as_root` 返回表指针，字段要走生成的访问器
- `test_retry.c` 与 `generated_client_example.c` 对着一个早已改名的 API 世代写的：`rpc_client_create()`、响应字段 `resp->data`、`BenchmarkService_Add()`、以及一个从未存在的 `rpc_benchmark.fbs`。重试功能本身**一直存在**，只是搬到了 client 上（`uvrpc_client_set_max_retries`）

最后两条的根因值得记住：`generate_dsl` 目标只覆盖了 `log_service.fbs` 一个 schema，而生成器**没有剥离注释**
—— 它把 schema 里那段讲语法的 `/* rpc_service ServiceName { ... } */` 当成真service，生成出无法编译的代码。
两处都已修在根上：DSL 生成泛化到多个 schema，解析前统一剥离注释。

**注册本身就是防腐化手段** —— 今天验收套件挖出的每个真实缺陷，根因都是"没有测试会编译这段代码"。

## 配套文档

- [RPC_CALL_GUIDE.md](RPC_CALL_GUIDE.md) —— 请求-响应 / 流式 / oneway 的选择依据
- [INPROC_README.md](INPROC_README.md) —— INPROC 传输
- [LOG_SERVICE_README.md](LOG_SERVICE_README.md) —— 日志服务示例（`schema/log_service.fbs`）
- `../benchmark/` —— 性能基准，用法见 [Benchmark](/guide/benchmark)

## 学习路径

**入门**：`simple_server.c` / `simple_client.c` → `test_oneway.c` → `streaming_demo.c`

**进阶**：`loop_injection_example.c` → `async_await_demo.c` → `concurrent_demo.c` →
`gateway_demo.c`

**深入**：`rpc_dsl_demo.c` → `uvbus_demo.c` → `sameloop_rpc_demo.c` → `benchmark/`

**调优**：`allocator_demo.c` → [Benchmark](/guide/benchmark) →
`uvrpc_client_call_batch()`

> 曾有一个 `perf_mode_demo.c` 演示"性能模式开关"。那个开关只是被存下来、从未生效，
> 已连同 API 一起删除，不要按这个名字找。

## 常见问题

**Q：示例能直接用于生产吗？**
不能。示例只演示 API 用法，缺错误处理、日志、监控与测试。

**Q：怎么改造成自己的服务？**
复制最接近的示例，换掉地址、handler 与 callback；handler 里 `req->params` 只在回调期间
有效，要跨回调保留必须自己拷贝（`include/uvrpc.h` 的 IMPORTANT 块）。

**Q：性能怎么测？**
用 `benchmark/` 而不是示例程序。测出来的数字只有在"顺序 ping-pong + 日志关闭 +
`UV_RUN_ONCE`"的前提下才有意义，UDP 的数字只在本机 loopback 上成立。

## 贡献新示例

1. 示例要能独立跑通，且只依赖公开 API；
2. 在 `CMakeLists.txt` 的 `create_example_target(...)` 列表里注册，否则不会被构建；
3. 在本页对应分类里加一行；
4. 跑一遍 `ctest` 确认没有回归。
