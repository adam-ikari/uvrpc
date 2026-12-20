/**
 * @file uvrpc_semaphore_internal.h
 * @brief Teardown hook shared by the semaphore and its scheduler user.
 *
 * The public semaphore API hands the caller's promise back through the
 * callback on cancel_wait, so cleanup must not free queued promises on its
 * own. uvasync's scheduler owns the promises it queued (permit promises) and
 * needs to reap them when it is destroyed with tasks still waiting; this is
 * the internal entry point for that.
 */

#ifndef UVRPC_SEMAPHORE_INTERNAL_H
#define UVRPC_SEMAPHORE_INTERNAL_H

#include "../include/uvrpc_primitives.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Clean up the semaphore, handing queued promises to @p release first.
 *
 * Same as uvrpc_semaphore_cleanup(), except that every queued waiter's promise
 * is passed to @p release (with @p ctx) instead of being dropped. The release
 * function owns the promise from then on; the waiter entry is freed here.
 *
 * @param semaphore Semaphore to clean up
 * @param release   Called once per queued promise; may be NULL
 * @param ctx       Passed through to @p release
 */
void uvrpc_semaphore_cleanup_with(uvrpc_semaphore_t* semaphore,
                                  void (*release)(uvrpc_promise_t* promise, void* ctx),
                                  void* ctx);

#ifdef __cplusplus
}
#endif

#endif /* UVRPC_SEMAPHORE_INTERNAL_H */
