# API Reference Index

Every function the public headers declare, one row each. The headers under
`include/` are the source of truth; `scripts/check_api_index.py` verifies this
page against them one to one.

**Status**: *stable* means the documented RPC/transport surface (`uvrpc.h`,
`uvbus.h`, `uvrpc_allocator.h`, TLS excluded). *experimental* means a low-level
building block or a deferred area: the async primitives and scheduler
(`uvrpc_primitives.h`, `uvasync.h`, `uvrpc_async.h`) and everything TLS (see
the project's TLS decision).

**Not here, on purpose**: `uvrpc_msgid.h` and `uvrpc_flatbuffers.h` live under
`src/`, not `include/` -- message-id generation and frame encoding/decoding are
internal, and the generated FlatBuffers accessors are codegen output, not a
hand-written API.

### uvasync.h -- scheduler

| Function | Status |
|---|---|
| `uvasync_context_create` | experimental |
| `uvasync_context_create_new` | experimental |
| `uvasync_context_destroy` | experimental |
| `uvasync_context_get_user_data` | experimental |
| `uvasync_context_set_user_data` | experimental |
| `uvasync_scheduler_create` | experimental |
| `uvasync_scheduler_destroy` | experimental |
| `uvasync_scheduler_get_active_count` | experimental |
| `uvasync_scheduler_get_concurrency_limit` | experimental |
| `uvasync_scheduler_get_pending_count` | experimental |
| `uvasync_scheduler_get_stats` | experimental |
| `uvasync_scheduler_reset_stats` | experimental |
| `uvasync_scheduler_set_concurrency` | experimental |
| `uvasync_scheduler_wait_all` | experimental |
| `uvasync_submit` | experimental |
| `uvasync_submit_and_wait` | experimental |
| `uvasync_submit_batch` | experimental |
| `uvasync_submit_batch_and_wait` | experimental |

### uvbus.h -- transport abstraction

| Function | Status |
|---|---|
| `uvbus_broadcast` | stable |
| `uvbus_client_new` | stable |
| `uvbus_client_send` | stable |
| `uvbus_config_free` | stable |
| `uvbus_config_new` | stable |
| `uvbus_config_set_address` | stable |
| `uvbus_config_set_close_callback` | stable |
| `uvbus_config_set_connect_callback` | stable |
| `uvbus_config_set_error_callback` | stable |
| `uvbus_config_set_loop` | stable |
| `uvbus_config_set_loop_registry` | stable |
| `uvbus_config_set_recv_callback` | stable |
| `uvbus_config_set_tls` | experimental |
| `uvbus_config_set_transport` | stable |
| `uvbus_connect` | stable |
| `uvbus_connect_with_callback` | stable |
| `uvbus_disconnect` | stable |
| `uvbus_free` | stable |
| `uvbus_get_address` | stable |
| `uvbus_get_loop` | stable |
| `uvbus_get_transport_type` | stable |
| `uvbus_is_connected` | stable |
| `uvbus_is_server` | stable |
| `uvbus_listen` | stable |
| `uvbus_loop_registry_free` | stable |
| `uvbus_loop_registry_new` | stable |
| `uvbus_send` | stable |
| `uvbus_send_to` | stable |
| `uvbus_server_new` | stable |
| `uvbus_stop` | stable |

### uvrpc.h -- RPC, server, client, context, configuration

| Function | Status |
|---|---|
| `uvrpc_client_call` | stable |
| `uvrpc_client_call_batch` | stable |
| `uvrpc_client_call_no_retry` | stable |
| `uvrpc_client_call_oneway` | stable |
| `uvrpc_client_connect` | stable |
| `uvrpc_client_connect_with_callback` | stable |
| `uvrpc_client_create` | stable |
| `uvrpc_client_disconnect` | stable |
| `uvrpc_client_free` | stable |
| `uvrpc_client_get_context` | stable |
| `uvrpc_client_get_loop` | stable |
| `uvrpc_client_get_max_retries` | stable |
| `uvrpc_client_get_pending_count` | stable |
| `uvrpc_client_set_context` | stable |
| `uvrpc_client_set_max_concurrent` | stable |
| `uvrpc_client_set_max_retries` | stable |
| `uvrpc_client_set_timeout` | stable |
| `uvrpc_config_free` | stable |
| `uvrpc_config_new` | stable |
| `uvrpc_config_set_address` | stable |
| `uvrpc_config_set_loop` | stable |
| `uvrpc_config_set_loop_registry` | stable |
| `uvrpc_config_set_max_clients` | stable |
| `uvrpc_config_set_max_concurrent` | stable |
| `uvrpc_config_set_max_pending_callbacks` | stable |
| `uvrpc_config_set_msgid_offset` | stable |
| `uvrpc_config_set_timeout` | stable |
| `uvrpc_config_set_tls` | experimental |
| `uvrpc_config_set_transport` | stable |
| `uvrpc_context_free` | stable |
| `uvrpc_context_get_data` | stable |
| `uvrpc_context_new` | stable |
| `uvrpc_context_new_with_cleanup` | stable |
| `uvrpc_request_free` | stable |
| `uvrpc_request_send_response` | stable |
| `uvrpc_request_send_response_more` | stable |
| `uvrpc_response_free` | stable |
| `uvrpc_response_is_stream_end` | stable |
| `uvrpc_response_is_stream_more` | stable |
| `uvrpc_response_send` | stable |
| `uvrpc_response_send_error` | stable |
| `uvrpc_response_send_stream` | stable |
| `uvrpc_server_create` | stable |
| `uvrpc_server_free` | stable |
| `uvrpc_server_get_client_count` | stable |
| `uvrpc_server_get_context` | stable |
| `uvrpc_server_get_total_requests` | stable |
| `uvrpc_server_get_total_responses` | stable |
| `uvrpc_server_register` | stable |
| `uvrpc_server_set_context` | stable |
| `uvrpc_server_start` | stable |
| `uvrpc_server_stop` | stable |
| `uvrpc_strerror` | stable |

### uvrpc_allocator.h -- allocation

| Function | Status |
|---|---|
| `uvrpc_alloc` | stable |
| `uvrpc_allocator_cleanup` | stable |
| `uvrpc_allocator_get_name` | stable |
| `uvrpc_allocator_get_type` | stable |
| `uvrpc_allocator_init` | stable |
| `uvrpc_calloc` | stable |
| `uvrpc_free` | stable |
| `uvrpc_realloc` | stable |
| `uvrpc_strdup` | stable |

### uvrpc_async.h -- async context and combinators

| Function | Status |
|---|---|
| `uvrpc_async_all` | experimental |
| `uvrpc_async_any` | experimental |
| `uvrpc_async_cancel_all` | experimental |
| `uvrpc_async_ctx_free` | experimental |
| `uvrpc_async_ctx_new` | experimental |
| `uvrpc_async_exec` | experimental |
| `uvrpc_async_race` | experimental |
| `uvrpc_async_result_free` | experimental |
| `uvrpc_async_retry` | experimental |
| `uvrpc_async_retry_with_backoff` | experimental |
| `uvrpc_async_timeout` | experimental |
| `uvrpc_client_call_async` | experimental |

### uvrpc_primitives.h -- promise, semaphore, waitgroup

| Function | Status |
|---|---|
| `uvrpc_get_count` | experimental |
| `uvrpc_promise_all` | experimental |
| `uvrpc_promise_all_settled` | experimental |
| `uvrpc_promise_all_sync` | experimental |
| `uvrpc_promise_cleanup` | experimental |
| `uvrpc_promise_create` | experimental |
| `uvrpc_promise_destroy` | experimental |
| `uvrpc_promise_get_error` | experimental |
| `uvrpc_promise_get_error_code` | experimental |
| `uvrpc_promise_get_result` | experimental |
| `uvrpc_promise_init` | experimental |
| `uvrpc_promise_is_fulfilled` | experimental |
| `uvrpc_promise_is_pending` | experimental |
| `uvrpc_promise_is_rejected` | experimental |
| `uvrpc_promise_race` | experimental |
| `uvrpc_promise_race_sync` | experimental |
| `uvrpc_promise_reject` | experimental |
| `uvrpc_promise_resolve` | experimental |
| `uvrpc_promise_set_callback` | experimental |
| `uvrpc_promise_then` | experimental |
| `uvrpc_promise_wait` | experimental |
| `uvrpc_semaphore_acquire_async` | experimental |
| `uvrpc_semaphore_cancel_wait` | experimental |
| `uvrpc_semaphore_cleanup` | experimental |
| `uvrpc_semaphore_get_available` | experimental |
| `uvrpc_semaphore_get_waiting_count` | experimental |
| `uvrpc_semaphore_init` | experimental |
| `uvrpc_semaphore_release` | experimental |
| `uvrpc_semaphore_set_permits` | experimental |
| `uvrpc_semaphore_try_acquire` | experimental |
| `uvrpc_waitgroup_add` | experimental |
| `uvrpc_waitgroup_cleanup` | experimental |
| `uvrpc_waitgroup_done` | experimental |
| `uvrpc_waitgroup_get_promise` | experimental |
| `uvrpc_waitgroup_init` | experimental |
