/**
 * @file uvrpc_async.h
 * @brief UVRPC Async/Await API
 * 
 * Provides coroutine-like async/await syntax for C by running the libuv event
 * loop inline: an awaited call blocks the calling thread until the response
 * arrives, and other work on the same loop runs in the meantime.
 * This API allows writing asynchronous code in a synchronous style.
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 * 
 * @copyright Copyright (c) 2026
 * @license MIT License
 * 
 * @section usage Usage Example
 * @code
 * uvrpc_async_ctx_t* ctx = uvrpc_async_ctx_new(loop);
 * 
 * UVRPC_ASYNC(ctx, 5000) {
 *     uvrpc_async_result_t* result;
 *     UVRPC_AWAIT(uvrpc_client_call_async(ctx, client, "echo", data, size, &result));
 *     if (result->error_code != 0) {
 *         // Handle error
 *     }
 *     // Use result->result and result->result_size
 *     uvrpc_async_result_free(result);
 * }
 * 
 * uvrpc_async_ctx_free(ctx);
 * @endcode
 */

#ifndef UVRPC_ASYNC_H
#define UVRPC_ASYNC_H

#include "uvrpc.h"
#include <uv.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Async context for await blocks
 *
 * Opaque structure representing an async context for executing
 * async/await blocks. One context serves one UVRPC_ASYNC block; the timeout
 * it is given applies to each awaited call in that block.
 */
typedef struct uvrpc_async_ctx uvrpc_async_ctx_t;

/**
 * @brief Async result structure
 * 
 * Contains the result of an async operation.
 */
typedef struct uvrpc_async_result {
    int status;              /**< @brief UVRPC_OK or error code */
    uint32_t msgid;          /**< @brief Message ID */
    int32_t error_code;      /**< @brief Error code from response */
    uint8_t* result;         /**< @brief Response data */
    size_t result_size;      /**< @brief Response data size */
    void* user_data;         /**< @brief User data */
} uvrpc_async_result_t;

/**
 * Create async context
 * @param loop libuv event loop
 * @return async context
 */
uvrpc_async_ctx_t* uvrpc_async_ctx_new(uv_loop_t* loop);

/**
 * Free async context
 * @param ctx async context
 */
void uvrpc_async_ctx_free(uvrpc_async_ctx_t* ctx);

/**
 * Execute async block
 *
 * The timeout applies to each awaited call individually, not to the block.
 *
 * A block is a region of the caller's code, not something the library can
 * detect the end of: it ends with uvrpc_async_cancel_all() (or by freeing the
 * context). Until then the context counts as running, and a second
 * uvrpc_async_exec() returns UVRPC_ERROR_INVALID_PARAM.
 *
 * @param ctx async context
 * @param timeout_ms timeout in milliseconds. 0 means no deadline: each awaited
 *        call then blocks until the response arrives or the loop runs out of
 *        work. On a socket transport the connection keeps the loop referenced,
 *        so a response that never comes means waiting forever -- pass a
 *        non-zero value unless the peer is known to answer.
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_async_exec(uvrpc_async_ctx_t* ctx, uint64_t timeout_ms);

/**
 * Client call with async/await
 * This function should be called within UVRPC_ASYNC block
 *
 * Blocks the calling thread while it runs the loop, so the response can be
 * received and dispatched. Other work on the same loop runs in the meantime --
 * this is not a nested or private loop.
 *
 * @param client RPC client
 * @param method method name
 * @param params request parameters
 * @param params_size parameter size
 * @param result output result pointer, owned by the caller; free it with
 *        uvrpc_async_result_free()
 * @return `UVRPC_OK` on success, `UVRPC_ERROR_TIMEOUT` if the deadline expired
 *         or the loop had nothing left that could produce a response,
 *         `UVRPC_ERROR_NO_MEMORY` if the result could not be copied out
 */
int uvrpc_client_call_async(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                             const char* method, const uint8_t* params,
                             size_t params_size, uvrpc_async_result_t** result);

/**
 * Free async result
 * @param result result to free
 */
void uvrpc_async_result_free(uvrpc_async_result_t* result);

/**
 * Execute multiple async calls concurrently and wait for all to complete (Promise.all)
 * @param ctx async context
 * @param clients array of RPC clients
 * @param methods array of method names
 * @param params_array array of parameters
 * @param params_sizes array of parameter sizes
 * @param results output array of results. The array itself is released with
 *        uvrpc_free() (see uvrpc_allocator.h); each element with
 *        uvrpc_async_result_free(). It is left untouched on failure.
 * @param count number of calls
 * @param timeout_ms timeout in milliseconds (0 for no timeout)
 * @return UVRPC_OK when every call completed, UVRPC_ERROR_TIMEOUT on timeout,
 *         or the first synchronous error when no call could be started at all
 *         (the wait then ends early: a refused call can never complete).
 *         A call the server answered with an error frame still counts as
 *         completed -- like allSettled, the error is in results[i]
 *         (status/error_code), so check it before using the payload.
 */
int uvrpc_async_all(uvrpc_async_ctx_t* ctx,
                     uvrpc_client_t** clients,
                     const char** methods,
                     const uint8_t** params_array,
                     size_t* params_sizes,
                     uvrpc_async_result_t*** results,
                     int count,
                     uint64_t timeout_ms);

/**
 * Execute multiple async calls concurrently and wait for any to complete (Promise.any)
 * @param ctx async context
 * @param clients array of RPC clients
 * @param methods array of method names
 * @param params_array array of parameters
 * @param params_sizes array of parameter sizes
 * @param result output result (caller must free)
 * @param completed_index index of the completed call
 * @param count number of calls
 * @param timeout_ms timeout in milliseconds (0 for no timeout)
 * @return UVRPC_OK with the first completed answer in @p result (and its
 *         index in @p completed_index), UVRPC_ERROR_TIMEOUT on timeout, or the
 *         first synchronous error when no call could be started. A call that
 *         was refused synchronously never wins, even though it has a slot.
 */
int uvrpc_async_any(uvrpc_async_ctx_t* ctx,
                     uvrpc_client_t** clients,
                     const char** methods,
                     const uint8_t** params_array,
                     size_t* params_sizes,
                     uvrpc_async_result_t** result,
                     int* completed_index,
                     int count,
                     uint64_t timeout_ms);

/**
 * Execute multiple async calls concurrently and wait for race (first to complete wins, similar to Promise.any)
 * @param ctx async context
 * @param clients array of RPC clients
 * @param methods array of method names
 * @param params_array array of parameters
 * @param params_sizes array of parameter sizes
 * @param result output result (caller must free)
 * @param completed_index index of the completed call
 * @param count number of calls
 * @param timeout_ms timeout in milliseconds (0 for no timeout)
 * @return UVRPC_OK on success, UVRPC_ERROR_TIMEOUT on timeout
 */
int uvrpc_async_race(uvrpc_async_ctx_t* ctx,
                     uvrpc_client_t** clients,
                     const char** methods,
                     const uint8_t** params_array,
                     size_t* params_sizes,
                     uvrpc_async_result_t** result,
                     int* completed_index,
                     int count,
                     uint64_t timeout_ms);

/**
 * Retry a call until it succeeds or the attempts run out.
 *
 * Delays `retry_delay_ms` between attempts, running the loop to wait it out
 * exactly the way every other wait in this API does. `0` means no retry, not
 * "retry immediately".
 *
 * @param ctx async context, inside a running UVRPC_ASYNC block
 * @param client RPC client
 * @param method method name
 * @param params request parameters
 * @param params_size parameter size
 * @param result output result pointer, freed and set to NULL between attempts
 * @param max_retries maximum number of retries (not counting the first try)
 * @param retry_delay_ms delay before each retry
 * @return `UVRPC_OK` when a call succeeded with no error code. Otherwise the
 *         last failure: the call's status if the call itself was rejected, or
 *         the response's `error_code` if the server answered with an error.
 *         Returns `UVRPC_ERROR_INVALID_STATE` if the context is not in a
 *         running block -- every attempt would be rejected for a reason no
 *         amount of retrying fixes.
 */
int uvrpc_async_retry(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                      const char* method, const uint8_t* params,
                      size_t params_size, uvrpc_async_result_t** result,
                      int max_retries, uint64_t retry_delay_ms);

/**
 * Execute async call with retry and exponential backoff (Promise.retry)
 *
 * Same as uvrpc_async_retry(), but the delay before attempt N is
 * `initial_delay_ms * backoff_multiplier^N`. `backoff_multiplier` below 1 is
 * clamped to 2.0, and `initial_delay_ms` of 0 becomes 100.
 *
 * @param ctx async context, inside a running UVRPC_ASYNC block
 * @param client RPC client
 * @param method method name
 * @param params request parameters
 * @param params_size parameter size
 * @param result output result pointer
 * @param max_retries maximum number of retries
 * @param initial_delay_ms delay before the first retry
 * @param backoff_multiplier multiplier for exponential backoff (e.g., 2.0)
 * @return as uvrpc_async_retry()
 */
int uvrpc_async_retry_with_backoff(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                                   const char* method, const uint8_t* params,
                                   size_t params_size, uvrpc_async_result_t** result,
                                   int max_retries, uint64_t initial_delay_ms,
                                   double backoff_multiplier);

/**
 * Execute async call with timeout (Promise.timeout)
 *
 * Requires the context to be inside a running block -- call
 * uvrpc_async_exec() first, exactly as for uvrpc_client_call_async(). This
 * arms that block's deadline and then makes the call. Outside a running block
 * it returns UVRPC_ERROR_INVALID_STATE without arming anything.
 *
 * @param ctx async context
 * @param client RPC client
 * @param method method name
 * @param params request parameters
 * @param params_size parameter size
 * @param result output result pointer
 * @param timeout_ms timeout in milliseconds
 * @return UVRPC_OK on success, UVRPC_ERROR_TIMEOUT on timeout,
 *         UVRPC_ERROR_INVALID_STATE outside a running block
 */
int uvrpc_async_timeout(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                         const char* method, const uint8_t* params,
                         size_t params_size, uvrpc_async_result_t** result,
                         uint64_t timeout_ms);

/**
 * Abandon the current async block.
 *
 * Stops the deadline and resets the block, so the code after a
 * `goto async_cleanup` runs with nothing still armed. This is what the
 * `async_cleanup` label in a UVRPC_ASYNC block is for.
 *
 * It cannot cancel work in flight: an awaited call blocks until it has
 * answered or its deadline expired, so by the time you can call this there is
 * no call of yours still waiting. To stop a request you have not issued yet,
 * do not issue it. For the same reason there is no "how many are in flight"
 * query on this API, and there never was a useful one -- see the removed
 * uvrpc_async_get_pending_count(), which could only ever return 0.
 *
 * Do not call this from inside a response callback.
 *
 * @param ctx async context
 * @return UVRPC_OK on success
 */
int uvrpc_async_cancel_all(uvrpc_async_ctx_t* ctx);

/* Helper macros for async/await syntax.
 *
 * The block form is a bare `goto async_cleanup` on failure, so the label has to
 * exist in the enclosing function -- that is why both macros can only be used
 * inside a function that also has one. Neither macro blocks on its own: the
 * awaited call does, by running the loop. */
#define UVRPC_ASYNC(ctx, timeout_ms) \
    { \
        int _async_status = uvrpc_async_exec((ctx), (timeout_ms)); \
        if (_async_status != UVRPC_OK) { \
            fprintf(stderr, "Async exec failed: %d\n", _async_status); \
            goto async_cleanup; \
        } \
    }

#define UVRPC_AWAIT(call) \
    do { \
        int _await_status = (call); \
        if (_await_status != UVRPC_OK) { \
            fprintf(stderr, "Await failed: %d\n", _await_status); \
            goto async_cleanup; \
        } \
    } while(0)

#ifdef __cplusplus
}
#endif

#endif /* UVRPC_ASYNC_H */
