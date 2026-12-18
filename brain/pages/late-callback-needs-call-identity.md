---
id: late-callback-needs-call-identity
title: "能晚于等待者到达的回调，必须携带它所属调用的身份"
category: decision
status: active
tags: [lifetime, async, callback]
created: "2026-12-18T21:34:56"
updated: "2026-12-18T21:35:17"
---

<!-- compiled_truth -->
## Constraint

一个回调如果在它的等待者返回之后仍可能被触发，就必须携带 **发起它的那次调用的身份**，接收方在写入任何共享槽位之前先验证这个身份。只带一个共享句柄（token）或一个可复用的槽位号是不够的：两者在等待者返回后都还能被下一次调用复用。

## 为什么状态码相同不等于对象相同

等待超时并不取消底层请求。client 的 pending slot 会保留到响应到达或它自己的 deadline；组合子的 slot 也一样。迟到的响应回来后：

- 阻塞 await 的回调写 `pending_results[current_call]`，而 `current_call` 已经属于下一次 await；
- 组合子的回调写 `concurrent_results[index]`，而 `concurrent_active` 已被下一次调用重新置 1。

两种都可以让一条无关的调用拿到上一条的 payload，或者拿到半填的结果数组。返回值、错误码都可能是“正常”的，只有内容对不上。

## 做法

每次调用取一个单调递增的 `generation`，回调的私有块（await 的 `async_call_ref_t`、组合子的 `concurrent_call_slot_t`）记住签发时的值；回调先比较，不匹配就丢弃。身份随调用走，不随共享对象走。

同一类还有 `uvbus_connect_with_callback`：回调存在 transport 上，报告一次后必须恢复之前的一对，否则下一次 connect 会用一个可能已释放的 ctx 再次调用它。


## Timeline

- time: 2026-12-18T21:34:56
  kind: decision
  summary: "Created this page: 能晚于等待者到达的回调，必须携带它所属调用的身份"
  source: commits 7b6a46d / 22a52b7
  affects: [late-callback-needs-call-identity]

- time: 2026-12-18T21:35:17
  kind: decision
  summary: "写入 generation 判据"
  source: commit 7b6a46d
  affects: [late-callback-needs-call-identity]

- time: 2026-12-18T21:35:17
  kind: evidence
  summary: "阻塞 await：500ms 迟到答案在第二次调用等待时到达，旧代码返回 'first'（[A9]，修复后 'second'）。组合子：300ms 迟到答案在新一次调用等待时到达，旧代码 result_size=5，修复后 6（mutation stale-combinator-generation 变红）。uvbus：五传输第二次 connect 让一次性回调再次触发（probe.calls=2），修复后为 1（mutation connect-once-dispatched）。"
  source: commits 7b6a46d / 22a52b7
  affects: [callback-hold-refunded-on-synchronous-refusal]
