/**
 * @file uvrpc_primitives.h
 * @brief UVRPC Async Programming Primitives
 * 
 * Provides async programming patterns for concurrent control in UVRPC:
 * - Promise/Future pattern for async operation results
 * - Semaphore for limiting concurrent operations
 * - WaitGroup for waiting on multiple async operations
 * 
 * Design Principles:
 * - Zero-allocation where possible (stack-allocated structures)
 * - Works with libuv event loop (no blocking calls)
 * - Single-threaded event loop model (no thread safety needed)
 * - Minimal dependencies (only libuv and std C)
 * - Clear error handling
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 * 
 * @copyright Copyright (c) 2026
 * @license MIT License
 * 
 * @section usage Usage Examples
 * 
 * @subsection semaphore Semaphore Example
 * @code
 * // Limit to 10 concurrent RPC calls
 * uvrpc_semaphore_t sem;
 * uvrpc_semaphore_init(&sem, loop, 10);
 * 
 * for (int i = 0; i < 100; i++) {
 *     uvrpc_promise_t* permit = uvrpc_promise_create(loop);
 *     uvrpc_promise_then(permit, on_acquired, &requests[i]);
 *     uvrpc_semaphore_acquire_async(&sem, permit);
 * }
 * 
 * // In the callback, make RPC call then release
 * void on_acquired(uvrpc_promise_t* permit, void* ctx) {
 *     request_t* req = (request_t*)ctx;
 *     uvrpc_client_call(client, req->method, req->params, req->size, on_response, req);
 * }
 * 
 * void on_response(uvrpc_response_t* resp, void* ctx) {
 *     request_t* req = (request_t*)ctx;
 *     // Process response
 *     uvrpc_semaphore_release(&sem);
 * }
 * @endcode
 * 
 * @subsection waitgroup WaitGroup Example
 * @code
 * // Wait for 5 RPC calls to complete
 * uvrpc_waitgroup_t wg;
 * uvrpc_waitgroup_init(&wg, loop);
 * uvrpc_waitgroup_add(&wg, 5);
 *
 * // Taken while the calls are still outstanding, so it settles once
 * uvrpc_promise_t* done = uvrpc_promise_create(loop);
 * uvrpc_waitgroup_get_promise(&wg, done);
 * uvrpc_promise_then(done, on_all_done, user_data);
 *
 * for (int i = 0; i < 5; i++) {
 *     uvrpc_client_call(client, methods[i], params[i], sizes[i], on_one_done, &wg);
 * }
 *
 * void on_one_done(uvrpc_response_t* resp, void* ctx) {
 *     uvrpc_waitgroup_t* wg = (uvrpc_waitgroup_t*)ctx;
 *     // Process individual response
 *     uvrpc_waitgroup_done(wg);   // the fifth one settles `done`
 * }
 *
 * void on_all_done(uvrpc_promise_t* promise, void* user_data) {
 *     // All 5 calls completed
 * }
 *
 * // Afterwards:
 * uvrpc_waitgroup_cleanup(&wg);
 * uvrpc_promise_destroy(done);
 * @endcode
 * 
 * @subsection promise Promise Example
 * @code
 * // Chain async operations
 * uvrpc_promise_t promise;
 * uvrpc_promise_init(&promise, loop);
 * 
 * // Step 1: Get user
 * uvrpc_client_call(client, "getUser", user_id, sizeof(user_id), on_user, &promise);
 * 
 * void on_user(uvrpc_response_t* resp, void* ctx) {
 *     uvrpc_promise_t* promise = (uvrpc_promise_t*)ctx;
 *     
 *     if (resp->error_code != 0) {
 *         uvrpc_promise_reject(promise, resp->error_code, "Failed to get user");
 *         return;
 *     }
 *     
 *     // Step 2: Get user orders (chain)
 *     uvrpc_promise_set_callback(promise, on_orders, promise);
 *     uvrpc_client_call(client, "getOrders", resp->result, resp->result_size, on_orders, promise);
 * }
 * 
 * void on_orders(uvrpc_response_t* resp, void* ctx) {
 *     uvrpc_promise_t* promise = (uvrpc_promise_t*)ctx;
 *     
 *     if (resp->error_code != 0) {
 *         uvrpc_promise_reject(promise, resp->error_code, "Failed to get orders");
 *         return;
 *     }
 *     
 *     // Resolve promise with final result
 *     uvrpc_promise_resolve(promise, resp->result, resp->result_size);
 * }
 * 
 * // Final callback when chain completes
 * void on_final(uvrpc_promise_t* promise, void* user_data) {
 *     if (uvrpc_promise_is_fulfilled(promise)) {
 *         uint8_t* result;
 *         size_t size;
 *         uvrpc_promise_get_result(promise, &result, &size);
 *         // Use result
 *     } else {
 *         const char* error = uvrpc_promise_get_error(promise);
 *         // Handle error
 *     }
 * }
 * 
 * uvrpc_promise_then(&promise, on_final, user_data);
 * @endcode
 */

#ifndef UVRPC_PRIMITIVES_H
#define UVRPC_PRIMITIVES_H

#include "uvrpc.h"
#include <uv.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Forward Declarations
 * ============================================================================ */

typedef struct uvrpc_promise uvrpc_promise_t;
typedef struct uvrpc_semaphore uvrpc_semaphore_t;
typedef struct uvrpc_waitgroup uvrpc_waitgroup_t;

/* ============================================================================
 * Promise/Future Pattern
 * ============================================================================ */

/**
 * @brief Promise state enumeration
 */
typedef enum {
    UVRPC_PROMISE_PENDING = 0,    /**< @brief Promise is pending */
    UVRPC_PROMISE_FULFILLED = 1,  /**< @brief Promise resolved successfully */
    UVRPC_PROMISE_REJECTED = 2    /**< @brief Promise rejected with error */
} uvrpc_promise_state_t;

/**
 * @brief Promise result callback type
 *
 * Called when the promise is fulfilled or rejected.
 *
 * @param promise Promise instance
 * @param user_data User data provided in uvrpc_promise_then()
 */
typedef void (*uvrpc_promise_callback_t)(uvrpc_promise_t* promise, void* user_data);

/**
 * @brief Promise structure
 * 
 * Represents an async operation that will complete in the future.
 * Can be fulfilled (success) or rejected (error).
 * 
 * @note This structure should be allocated on stack or via uvrpc_alloc().
 *       Do not free it while callbacks may still be pending.
 */
struct uvrpc_promise {
    uv_loop_t* loop;                          /**< @brief libuv event loop */
    uvrpc_promise_state_t state;              /**< @brief Current state */
    uint8_t* result;                          /**< @brief Result data (if fulfilled) */
    size_t result_size;                       /**< @brief Result size */
    char* error_message;                      /**< @brief Error message (if rejected) */
    int32_t error_code;                       /**< @brief Error code (if rejected) */
    uvrpc_promise_callback_t callback;        /**< @brief Completion callback */
    void* callback_data;                      /**< @brief User data for callback */
    uv_async_t async_handle;                  /**< @brief Async handle for callback */
    int is_callback_scheduled;                /**< @brief Whether callback is scheduled */
};

/**
 * @defgroup PromiseAPI Promise API
 * @brief Functions for Promise/Future pattern
 * @{
 */

/**
 * @brief Initialize a promise
 * 
 * @param promise Promise structure to initialize
 * @param loop libuv event loop
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_promise_init(uvrpc_promise_t* promise, uv_loop_t* loop);

/**
 * @brief Cleanup a promise
 * 
 * Frees the payload (result bytes, error message) and closes the embedded
 * libuv handle. Does not free the promise structure itself.
 * 
 * @param promise Promise to cleanup
 * 
 * @note uv_close() only *queues* the close: libuv keeps pointing at the handle
 *       and reads it the next time the loop runs. The structure therefore has
 *       to stay valid until the loop has been given a turn afterwards, so it
 *       is safe to return from a function that holds a stack-local promise
 *       only if no further uv_run() happens first. uvrpc_promise_all_sync()
 *       once got this wrong and segfaulted on the following uv_run().
 *       uvrpc_promise_destroy() releases a uvrpc_promise_create() result
 *       without that requirement.
 */
void uvrpc_promise_cleanup(uvrpc_promise_t* promise);

/**
 * @brief Resolve a promise with a result
 * 
 * @param promise Promise to resolve
 * @param result Result data
 * @param result_size Size of result data
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_promise_resolve(uvrpc_promise_t* promise, const uint8_t* result, size_t result_size);

/**
 * @brief Reject a promise with an error
 * 
 * @param promise Promise to reject
 * @param error_code Error code
 * @param error_message Error message
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_promise_reject(uvrpc_promise_t* promise, int32_t error_code, const char* error_message);

/**
 * @brief Set callback for promise completion
 *
 * The callback will be called when the promise is fulfilled or rejected.
 *
 * @param promise Promise instance
 * @param callback Completion callback
 * @param user_data User data passed to callback
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_promise_then(uvrpc_promise_t* promise, uvrpc_promise_callback_t callback, void* user_data);

/**
 * @brief Set intermediate callback for promise chaining
 *
 * This is an alias for uvrpc_promise_then() used for internal chaining.
 *
 * @param promise Promise instance
 * @param callback Completion callback
 * @param user_data User data passed to callback
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_promise_set_callback(uvrpc_promise_t* promise, uvrpc_promise_callback_t callback, void* user_data);

/**
 * @brief Check if promise is fulfilled
 *
 * @param promise Promise instance
 * @return 1 if fulfilled, 0 otherwise
 */
int uvrpc_promise_is_fulfilled(uvrpc_promise_t* promise);

/**
 * @brief Check if promise is rejected
 * 
 * @param promise Promise instance
 * @return 1 if rejected, 0 otherwise
 */
int uvrpc_promise_is_rejected(uvrpc_promise_t* promise);

/**
 * @brief Check if promise is pending
 * 
 * @param promise Promise instance
 * @return 1 if pending, 0 otherwise
 */
int uvrpc_promise_is_pending(uvrpc_promise_t* promise);

/**
 * @brief Get result from fulfilled promise
 * 
 * @param promise Promise instance
 * @param result Output pointer to result data
 * @param result_size Output pointer to result size
 * @return UVRPC_OK on success, error code on failure
 * 
 * @note Both outputs are set to `NULL` / `0` before anything can fail, so a
 *       caller that ignores the return value reads an empty result rather than
 *       an uninitialised one. The result points into the promise and stays
 *       valid until the promise is resolved again, cleaned up or destroyed.
 */
int uvrpc_promise_get_result(uvrpc_promise_t* promise, uint8_t** result, size_t* result_size);

/**
 * @brief Get error from rejected promise
 * 
 * @param promise Promise instance
 * @return Error message string, or NULL if not rejected
 */
const char* uvrpc_promise_get_error(uvrpc_promise_t* promise);

/**
 * @brief Get error code from rejected promise
 * 
 * @param promise Promise instance
 * @return Error code, or 0 if not rejected
 */
int32_t uvrpc_promise_get_error_code(uvrpc_promise_t* promise);

/**
 * @brief Create and initialize a Promise (convenience function)
 * 
 * Combines malloc() + uvrpc_promise_init() for easier use.
 * 
 * @code
 * uvrpc_promise_t* promise = uvrpc_promise_create(loop);
 * if (promise) {
 *     // Use promise
 *     uvrpc_promise_destroy(promise);  // Cleanup when done
 * }
 * @endcode
 * 
 * @param loop libuv event loop
 * @return Pointer to allocated and initialized promise, or NULL on failure
 */
uvrpc_promise_t* uvrpc_promise_create(uv_loop_t* loop);

/**
 * @brief Cleanup and free a Promise (convenience function)
 * 
 * Releases the payload immediately and hands the structure back once the loop
 * has run the close for the handle it holds -- uv_close() only queues that
 * close, so freeing on the spot would leave libuv reading memory that had
 * already been given back.
 * 
 * @param promise Promise to destroy (must be allocated with uvrpc_promise_create())
 * 
 * @note The memory goes one loop turn after this returns rather than inside
 *       it. Nothing is reachable by then: the payload is already released.
 *       Because a handle may not be closed twice, do not pass a promise here
 *       after uvrpc_promise_cleanup() on the same one -- it is left alone
 *       rather than released.
 */
void uvrpc_promise_destroy(uvrpc_promise_t* promise);

/**
 * @brief Wait for Promise to complete synchronously (blocking)
 * 
 * Runs the event loop until the promise is fulfilled or rejected. Other work on
 * the same loop runs while it waits, which is the point: a response arriving on
 * an open client connection is processed here and settles the promise.
 * WARNING: This blocks the current thread, do not use in event loop callbacks.
 * 
 * If the loop runs out of work while the promise is still pending -- there is
 * nothing left that could settle it -- this gives up and returns
 * `UVRPC_ERROR_TIMEOUT` rather than reporting success.
 * 
 * @code
 * uvrpc_promise_t* p = uvrpc_promise_create(loop);
 * // ... do async work that resolves/rejects p ...
 * 
 * // Wait for completion (blocks until promise settles)
 * int ret = uvrpc_promise_wait(p);
 * if (ret == UVRPC_OK) {
 *     uint8_t* result = NULL;
 *     size_t size = 0;
 *     if (uvrpc_promise_get_result(p, &result, &size) == UVRPC_OK) {
 *         // Use result
 *     }
 * }
 * 
 * uvrpc_promise_destroy(p);
 * @endcode
 * 
 * @param promise Promise to wait for
 * @return `UVRPC_OK` if fulfilled, the promise's error code if rejected,
 *         `UVRPC_ERROR_TIMEOUT` if the loop ran out of work first
 */
int uvrpc_promise_wait(uvrpc_promise_t* promise);

/** @} */

/* ============================================================================
 * Semaphore Pattern (JavaScript-style)
 * ============================================================================ */

/**
 * @brief Semaphore structure
 * 
 * Controls concurrent operations by limiting the number of permits available.
 * 
 * JavaScript-style usage:
 * @code
 * uvrpc_semaphore_t sem;
 * uvrpc_semaphore_init(&sem, &loop, 3);  // Max 3 concurrent operations
 * 
 * uvrpc_promise_t* p = malloc(sizeof(uvrpc_promise_t));
 * uvrpc_promise_init(p, &loop);
 * uvrpc_semaphore_acquire_async(&sem, p);
 * 
 * uvrpc_promise_then(p, [](auto* promise, auto* ctx) {
 *     // Permit acquired, do work
 *     uvrpc_semaphore_release(&sem);
 *     uvrpc_promise_cleanup(p);
 *     free(p);
 * }, NULL);
 * @endcode
 * 
 * @note Single-threaded: safe for single event loop use only.
 */
typedef struct semaphore_waiter semaphore_waiter_t;

struct uvrpc_semaphore {
    uv_loop_t* loop;                          /**< @brief libuv event loop */
    int permits;                              /**< @brief Available permits */
    int waiting;                              /**< @brief Number of waiting operations */
    semaphore_waiter_t* waiter_head;          /**< @brief Per-semaphore waiter queue */
    uv_async_t async_handle;                  /**< @brief Async handle for notifying waiters */
};

/**
 * @defgroup SemaphoreAPI Semaphore API
 * @brief Functions for Semaphore pattern
 * @{
 */

/**
 * @brief Initialize a semaphore
 * 
 * @param semaphore Semaphore structure to initialize
 * @param loop libuv event loop
 * @param permits Initial number of permits
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_semaphore_init(uvrpc_semaphore_t* semaphore, uv_loop_t* loop, int permits);

/**
 * @brief Cleanup a semaphore
 * 
 * @param semaphore Semaphore to cleanup
 */
void uvrpc_semaphore_cleanup(uvrpc_semaphore_t* semaphore);

/**
 * @brief Acquire a semaphore permit asynchronously (JavaScript-style)
 * 
 * Returns a Promise that resolves when a permit is acquired.
 * 
 * JavaScript-style usage:
 * @code
 * uvrpc_promise_t* promise = malloc(sizeof(uvrpc_promise_t));
 * uvrpc_promise_init(promise, &loop);
 * 
 * if (uvrpc_semaphore_acquire_async(&sem, promise) == UVRPC_OK) {
 *     uvrpc_promise_then(promise, on_permit_acquired, context);
 * }
 * @endcode
 * 
 * @param semaphore Semaphore instance
 * @param promise Promise to resolve when permit is acquired
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_semaphore_acquire_async(uvrpc_semaphore_t* semaphore, 
                                    uvrpc_promise_t* promise);

/**
 * @brief Cancel a pending acquire
 *
 * Removes @p promise from the semaphore's waiter queue if it is still there.
 * The promise itself is left untouched -- it stays pending and its owner
 * decides what to do with it -- so this is the way for a caller that has
 * given up waiting to detach without leaving the semaphore holding a pointer
 * into memory it is about to release.
 *
 * @param semaphore Semaphore instance
 * @param promise Promise previously passed to uvrpc_semaphore_acquire_async()
 * @return UVRPC_OK if the waiter was removed, UVRPC_ERROR_NOT_FOUND if the
 *         promise is not queued (already admitted, or never queued)
 */
int uvrpc_semaphore_cancel_wait(uvrpc_semaphore_t* semaphore,
                               uvrpc_promise_t* promise);

/**
 * @brief Release a semaphore permit
 * 
 * Wakes up one waiting operation if any.
 * 
 * @param semaphore Semaphore instance
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_semaphore_release(uvrpc_semaphore_t* semaphore);

/**
 * @brief Try to acquire a permit (immediate, non-blocking)
 * 
 * @param semaphore Semaphore instance
 * @return 1 if permit acquired, 0 if no permit available
 */
int uvrpc_semaphore_try_acquire(uvrpc_semaphore_t* semaphore);

/**
 * @brief Get available permit count
 * 
 * @param semaphore Semaphore instance
 * @return Number of available permits
 */
int uvrpc_semaphore_get_available(uvrpc_semaphore_t* semaphore);

/**
 * @brief Get waiting operation count
 * 
 * @param semaphore Semaphore instance
 * @return Number of waiting operations
 */
int uvrpc_semaphore_get_waiting_count(uvrpc_semaphore_t* semaphore);

/**
 * @brief Replace the available permit count
 *
 * For callers that resize a limit at runtime. A value below zero is allowed
 * and means "more work is in flight than the new limit allows": pending
 * waiters stay queued until enough releases bring the count back above zero.
 * Raising the count wakes as many waiters as the new permits cover.
 *
 * @param semaphore Semaphore instance
 * @param permits New number of available permits
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_semaphore_set_permits(uvrpc_semaphore_t* semaphore, int permits);

/** @} */

/* ============================================================================
 * Wait Group Pattern (JavaScript-style)
 * ============================================================================ */

/**
 * @brief WaitGroup structure
 *
 * Usage:
 * @code
 * uvrpc_waitgroup_t wg;
 * uvrpc_waitgroup_init(&wg, &loop);
 * uvrpc_waitgroup_add(&wg, 10);
 *
 * // In each async operation callback:
 * uvrpc_waitgroup_done(&wg);
 *
 * // Get completion promise, taken while the work is still outstanding
 * uvrpc_promise_t* p = uvrpc_promise_create(&loop);
 * uvrpc_waitgroup_get_promise(&wg, p);
 *
 * uvrpc_promise_then(p, on_all_done, context);
 * @endcode
 */
struct uvrpc_waitgroup {
    uv_loop_t* loop;                          /**< @brief libuv event loop */
    int count;                                /**< @brief Operation count */
    /* Set by uvrpc_waitgroup_get_promise(), cleared once the count reaches
     * zero and the promise has been settled. It belongs to the caller: init did
     * not allocate it and cleanup does not free it. Without this field the
     * completion promise was settled by get_promise() itself, immediately --
     * so a wait group's callback fired while every operation was still
     * outstanding, which is the one thing the pattern exists to prevent. */
    uvrpc_promise_t* completion_promise;
};

/**
 * @defgroup WaitGroupAPI WaitGroup API
 * @brief Functions for WaitGroup pattern
 * @{
 */

/**
 * @brief Initialize a wait group
 *
 * @param wg WaitGroup structure to initialize
 * @param loop libuv event loop
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_waitgroup_init(uvrpc_waitgroup_t* wg, uv_loop_t* loop);

/**
 * @brief Cleanup a wait group
 * 
 * @param wg WaitGroup to cleanup
 */
void uvrpc_waitgroup_cleanup(uvrpc_waitgroup_t* wg);

/**
 * @brief Add operations to wait for
 * 
 * @param wg WaitGroup instance
 * @param delta Number of operations to add (can be negative)
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_waitgroup_add(uvrpc_waitgroup_t* wg, int delta);

/**
 * @brief Signal one operation complete
 * 
 * Decrements the count. When count reaches 0, the completion promise is resolved.
 * 
 * @param wg WaitGroup instance
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_waitgroup_done(uvrpc_waitgroup_t* wg);

/**
 * @brief Get current count
 * 
 * @param wg WaitGroup instance
 * @return Current operation count
 */
int uvrpc_get_count(uvrpc_waitgroup_t* wg);

/**
 * @brief Get completion promise (JavaScript-style)
 *
 * Hands back a promise that resolves when the count reaches zero. If nothing
 * is outstanding it resolves at once, which is the same thing: an idle wait
 * group has already finished.
 *
 * The promise is yours -- this only ever resolves it, and does not free it.
 * Take it once: after it fires the wait group detaches it, so a later
 * add()/done() cycle cannot settle it a second time.
 *
 * JavaScript-style usage:
 * @code
 * uvrpc_waitgroup_add(&wg, 10);
 *
 * // In each async operation callback:
 * uvrpc_waitgroup_done(&wg);
 *
 * uvrpc_promise_t* p = uvrpc_promise_create(&loop);
 * uvrpc_waitgroup_get_promise(&wg, p);
 * uvrpc_promise_then(p, on_all_complete, context);
 * @endcode
 *
 * Note the order: the promise is taken with the work outstanding, so the
 * callback fires once, when the tenth done() lands.
 *
 * @param wg WaitGroup instance
 * @param promise Promise to resolve when count reaches 0
 * @return UVRPC_OK on success, error code on failure
 */
int uvrpc_waitgroup_get_promise(uvrpc_waitgroup_t* wg, uvrpc_promise_t* promise);

/** @} */

/* ============================================================================
 * Promise Combinators (JavaScript-style)
 * ============================================================================ */

/**
 * @defgroup PromiseCombinators Promise Combinators
 * @brief JavaScript-style Promise combinators (all, race, allSettled)
 * @{
 */

/**
 * @brief Promise.all() - Wait for all promises to fulfill
 * 
 * Similar to JavaScript's Promise.all(). Waits for all promises to fulfill.
 * If any promise rejects, the combined promise rejects immediately.
 * 
 * @param promises Array of promises
 * @param count Number of promises
 * @param combined Promise to hold combined result
 * @param loop libuv event loop
 * @return UVRPC_OK on success, error code on failure. Returns
 *         UVRPC_ERROR_INVALID_PARAM when an element of @p promises is NULL or
 *         appears twice: one promise carries one callback, so a repeated entry
 *         would be counted twice but report once, and the combinator would
 *         never settle.
 *
 * @warning After this call the context keeps pointers to every promise in
 *          @p promises (each one's callback is set to it). All promises and
 *          @p combined must outlive the last of them completing -- destroying
 *          one earlier leaves the callback with a dangling pointer. A
 *          rejected promise still counts as completing, so all must settle
 *          even though the combined promise rejects on the first rejection.
 */
/* The combined result is a packed byte blob, in input order:
 *     int count;
 *     count x { size_t result_size; uint8_t result[result_size]; }
 * Nothing pads it, so fields after the first are not naturally aligned.
 * Read multi-byte fields with memcpy(), never by casting the pointer. */
int uvrpc_promise_all(
    uvrpc_promise_t** promises,
    int count,
    uvrpc_promise_t* combined,
    uv_loop_t* loop);

/**
 * @brief Promise.race() - Wait for first promise to complete
 * 
 * Similar to JavaScript's Promise.race(). Resolves or rejects when the first
 * promise completes (fulfills or rejects).
 * 
 * @param promises Array of promises
 * @param count Number of promises
 * @param combined Promise to hold first result
 * @param loop libuv event loop
 * @return UVRPC_OK on success, error code on failure. Returns
 *         UVRPC_ERROR_INVALID_PARAM when an element of @p promises is NULL:
 *         it can never report, so a race whose only entries are NULL would
 *         never settle. (A repeated entry is allowed here, unlike all(): the
 *         first completion decides and the duplicate is detached with the
 *         rest of the losers.)
 *
 * @warning The race is decided by the first completion, but the participants
 *          array is copied: after this returns the caller may free its own
 *          array. Every participant and @p combined must still be alive when
 *          the race is decided -- a participant destroyed before that leaves
 *          the context with a dangling pointer (the losing ones are detached
 *          once the race is decided, so they may be destroyed afterwards).
 *          A loser that never completes keeps no memory alive: the context is
 *          released at decision time, not when every participant settles.
 */
int uvrpc_promise_race(
    uvrpc_promise_t** promises,
    int count,
    uvrpc_promise_t* combined,
    uv_loop_t* loop);

/**
 * @brief Promise.allSettled() - Wait for all promises to complete
 * 
 * Similar to JavaScript's Promise.allSettled(). Waits for all promises to complete
 * (fulfill or reject), collecting all results and errors.
 * 
 * @param promises Array of promises
 * @param count Number of promises
 * @param combined Promise to hold settled results
 * @param loop libuv event loop
 * @return UVRPC_OK on success, error code on failure. Returns
 *         UVRPC_ERROR_INVALID_PARAM when an element of @p promises is NULL or
 *         appears twice, for the same reason as uvrpc_promise_all().
 */
/* The combined result is a packed byte blob, in input order:
 *     int count;
 *     count x {
 *         uint8_t status;          // 1 fulfilled, 2 rejected
 *         if fulfilled: size_t result_size; uint8_t result[result_size];
 *         if rejected:  int32_t error_code; char message[];  // NUL-terminated
 *     }
 * Nothing pads it, so fields after the status byte are not naturally aligned.
 * Read multi-byte fields with memcpy(), never by casting the pointer. */
int uvrpc_promise_all_settled(
    uvrpc_promise_t** promises,
    int count,
    uvrpc_promise_t* combined,
    uv_loop_t* loop);

/**
 * @brief Promise.all() - Synchronous version (blocking)
 * 
 * Convenience function that creates combined promise, runs event loop,
 * and waits for completion. WARNING: Blocks the current thread.
 * 
 * @code
 * uvrpc_promise_t* promises[N];
 * // ... create promises ...
 * 
 * uint8_t* result = NULL;
 * size_t result_size = 0;
 * int ret = uvrpc_promise_all_sync(promises, N, &result, &result_size, loop);
 * if (ret == UVRPC_OK) {
 *     // Use result
 * }
 * uvrpc_free(result);
 * @endcode
 * 
 * @param promises Array of promises
 * @param count Number of promises
 * @param result Output pointer to combined result data (caller must free)
 * @param result_size Output pointer to result size
 * @param loop libuv event loop
 * @return UVRPC_OK on success, error code on failure
 *
 * @note On failure @p result and @p result_size are left untouched: only a
 *       successful call writes them, so initialize them to NULL/0 before
 *       calling if you read them afterwards.
 *
 * @note On failure the combined promise has been released and the input
 *       promises are detached from the combinator, so their owner may still
 *       settle or release them afterwards.
 */
int uvrpc_promise_all_sync(
    uvrpc_promise_t** promises,
    int count,
    uint8_t** result,
    size_t* result_size,
    uv_loop_t* loop);

/**
 * @brief Promise.race() - Synchronous version (blocking)
 * 
 * Convenience function that waits for first promise to complete.
 * WARNING: Blocks the current thread.
 * 
 * @param promises Array of promises
 * @param count Number of promises
 * @param result Output pointer to first result data (caller must free)
 * @param result_size Output pointer to result size
 * @param loop libuv event loop
 * @return UVRPC_OK on success, error code on failure
 *
 * @note On failure @p result and @p result_size are left untouched: only a
 *       successful call writes them, so initialize them to NULL/0 before
 *       calling if you read them afterwards.
 *
 * @note On failure the combined promise has been released and the input
 *       promises are detached from the combinator, so their owner may still
 *       settle or release them afterwards.
 */
int uvrpc_promise_race_sync(
    uvrpc_promise_t** promises,
    int count,
    uint8_t** result,
    size_t* result_size,
    uv_loop_t* loop);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* UVRPC_PRIMITIVES_H */
