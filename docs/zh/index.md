---
layout: home

hero:
  name: "UVRPC"
  text: "超快速 C99 RPC 框架"
  tagline: "零线程，零锁，零可变全局。进程内往返在数十微秒量级。"
  actions:
    - theme: brand
      text: 快速开始
      link: /zh/guide/quick-start
    - theme: alt
      text: GitHub
      link: https://github.com/adam-ikari/uvrpc

features:
  - title: 🚀 超快速
    details: "基于 libuv 事件循环和 FlatBuffers 序列化。进程内传输的顺序往返在数十微秒量级；Benchmark 工作流会把实测数字连同测量它的硬件一起公布。"
    link: /zh/guide/benchmark
  - title: 🎯 极简设计
    details: "零线程、零锁、零可变全局。所有 I/O 由 libuv 事件循环管理，库代码无文件级可变全局变量。"
    link: /zh/guide/design-philosophy
  - title: 🔌 五种传输，统一 API
    details: "支持 TCP、UDP、IPC、INPROC、SAMELOOP 传输，仅改地址前缀即可切换，服务端/客户端 API 完全一致。"
    link: /zh/guide/api-guide
  - title: 📦 零拷贝
    details: "FlatBuffers 二进制序列化，进程内传输指针直传，最小化内存拷贝。"
  - title: 🔄 循环注入
    details: "支持自定义 libuv loop，多实例独立运行或共享循环，同循环调用零开销。"
  - title: 📚 类型安全
    details: "FlatBuffers DSL 声明服务，生成类型安全的 C 客户端/服务端桩代码，编译时检查。"
    link: /api/generated-api

---

::: tip UVRPC 的定位
UVRPC 是专注于**调用语义**的 RPC 框架——低延迟、小 payload、请求/响应。
它不是大数据传输管道；大数据场景请使用对象存储、流式管道或共享内存。
进程内传输已是零拷贝指针传递，对小 payload 已达最优。
:::

## UVRPC 是什么，不是什么

**它是一个面向单个 libuv loop 的小型 C RPC + 传输库：**

- 请求/响应、oneway、流式调用；FlatBuffers 或原始 payload
- 一套 API 背后的五种传输（TCP、UDP、IPC、INPROC、SAMELOOP）
- 循环注入：一个进程或多个进程里都可以有多个独立实例
- 可选的双向 TLS（`-DUVRPC_ENABLE_TLS=ON`，见 [TLS](/zh/guide/tls)）
- 无线程、无锁、无文件级可变全局

**它不是服务框架：**

- **没有服务发现、负载均衡或跨服务重试。** 需要这些就在前面放网关或 sidecar。
- **没有自动扩展。** 一个实例就是一个线程上的一个 loop。扩展要自己起更多实例
  （多进程，或每线程一个 loop），并自己负责路由。
- **没有授权、重放防护或证书管理。** 即使开了 TLS，对端也只是凭它出示的证书被认证。
- **UDP 不可靠，且只在 loopback 上验证。** 它按设计容忍丢包，不保证可靠，也没有拥塞控制。
- **不是大数据管道。** 帧有上限（TCP/IPC 默认 64 KB，UDP 64 KB）。大数据用共享内存或流式存储。
- **TLS 是可选项且仅限 TCP**，而且只支持双向（mTLS），没有单向模式。
- **CI 验证的是 Linux**（Ubuntu）。API 是 0.1.x，可能变化。

## 快速开始

```bash
git clone https://github.com/adam-ikari/uvrpc.git
cd uvrpc
./scripts/setup_deps.sh          # 构建内置 libuv/flatcc/mimalloc/gtest
./build.sh                        # Release + mimalloc（默认分配器）

# 运行 TCP echo 往返
./dist/bin/simple_server &
./dist/bin/simple_client
```

## 性能

顺序 ping-pong（单请求在途），8 字节负载，Release 构建，单线程，由 [`Benchmark` 工作流](https://github.com/adam-ikari/uvrpc/actions/workflows/benchmark.yml) 在 GitHub Actions runner 上实测。绝对值随主机而变，方法论见 [Benchmark](/zh/guide/benchmark)。

| 传输层 | 往返延迟 | 吞吐量 (1/延迟) | 适用场景 |
|--------|----------|-----------------|----------|
| SAMELOOP | 最快 | 同循环，vtable 旁路 |
| INPROC   | 最快 | 进程内零拷贝 |
| IPC      | 约慢 1.5 倍 | 本地进程间（Unix 套接字）|
| UDP      | 最慢 | 可丢包；仅本机 loopback |
| TCP      | 最慢 | 可靠网络 RPC |

> 延迟数字取决于机器，不亚于取决于库本身：两台镜像相同的 GitHub Actions runner
> 在同一份代码上就差出 2.2 倍。所以这里不发布固定数字。Benchmark 工作流会连同
> CPU、内存、内核和负载一起记录测量主机，并给出 5 次 10 万请求的中位数 —— 读数字
> 必须连同主机一起读，否则视为未经验证。可用
> `./dist/bin/perf_benchmark [requests] [transport]` 复现。

**与 gRPC 的对比。** 所有性能数字来自 `Benchmark` 工作流在 GitHub Actions runner 上的实测（run `45750463697`，AMD EPYC 9V74，load 2.24，5 次 × 100k，spread 均 1.0x）。该 run 上 UVRPC TCP 17.39 µs / 2,740 KiB，同步式阻塞调用 17.46 µs / 2,960 KiB，gRPC 同步 unary 87.01 µs / 18,256 KiB —— 延迟快约 5 倍、峰值 RSS 低约 6 倍。gRPC 对比只是信息性数据，不设门禁；唯一的传输基线门禁只比同族比值（INPROC/SAMELOOP、IPC/TCP、UDP/TCP），跨族比值反映 runner 硬件，不进门禁。5800H 开发机上的 24.68 vs 73.74 µs 是 sweep 优化的历史证据，不是基线。主机、原始样本和构建步骤见 [gRPC 对比章节](/zh/guide/benchmark)。

::: warning 关于"吞吐量"
上表"吞吐量"为顺序往返延迟的倒数（单请求在途），**非**流水线吞吐。
运行 `./dist/bin/perf_benchmark [请求数] [传输]` 复现。
:::

## 设计哲学

- **零线程**——所有 I/O 由 libuv 事件循环管理，无线程池、无后台 worker。
- **零锁**——单线程模型使互斥锁、自旋锁、原子操作都不必要。
- **零可变全局**——库代码无文件级可变全局变量（system/mimalloc 构建），所有状态在 context 对象中。

[阅读完整设计哲学 →](/zh/guide/design-philosophy)

## 传输层

| 传输 | 地址 | 何时使用 |
|------|------|---------|
| TCP  | `tcp://host:port` | 可靠网络 RPC |
| UDP  | `udp://host:port` | 高吞吐、可丢包 |
| IPC  | `ipc:///path`     | 本地进程间 |
| INPROC | `inproc://name` | 进程内零拷贝；需要注册表 |
| SAMELOOP | `sameloop://name` | 同循环，vtable 旁路；需要注册表 |

切换传输只需改地址前缀，一行代码。

## 后续

- [快速开始](/zh/guide/quick-start) — 5 分钟教程
- [构建安装](/zh/build-install) — 完整构建说明
- [API 指南](/zh/guide/api-guide) — 完整 API 文档
- [性能测试](/zh/guide/benchmark) — 方法论与数据

UVRPC 采用 MIT 许可证。[在 GitHub 上 Star →](https://github.com/adam-ikari/uvrpc)

