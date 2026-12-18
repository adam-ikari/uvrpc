/**
 * @file uvrpc_async.c
 * @brief UVRPC Async/Await Implementation
 * 
 * Provides coroutine-like async/await syntax by running the event loop inline.
 *
 * The blocking await used to be built on setjmp/longjmp: the response callback
 * longjmp'd straight back into the waiting call. That unwound the C stack out
 * of libuv, past the transport's own cleanup, so every await over a socket
 * transport leaked the read buffer libuv had just allocated. The wait is now an
 * ordinary loop -- issue the call, then uv_run() until the result is in place --
 * and callbacks end it by stopping the loop.
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 */

#include "../include/uvrpc_async.h"
#include "../include/uvrpc_allocator.h"
#include "uvrpc_client_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#define UVRPC_MAX_ASYNC_CALLS 100
#define UVRPC_MAX_CONCURRENT_CALLS 20

/* A backoff delay between retry attempts.
 *
 * Used to be a retry_context_t holding the client, method and params, with the
 * uv_timer_t embedded in it, and the timer callback did the retry and then freed
 * the struct -- the one containing the timer that was running it. Three defects
 * came out of that shape, all measured:
 *
 *   - the handle was never uv_close()d, so after any retry the loop could never
 *     be closed: uv_loop_close() returned UV_EBUSY (-16) permanently;
 *   - the callback fired once and freed itself, so `max_retries` did nothing.
 *     A server that failed four times before succeeding was still served only
 *     twice -- one call plus one retry -- no matter how many retries were asked
 *     for;
 *   - it returned UVRPC_ERROR to mean "a retry is scheduled", which the caller
 *     cannot distinguish from failure. That is why concurrent_demo has always
 *     printed "[Async] Retry failed" against a server that answers every time.
 *
 * Retrying is now inline in the retry functions, where the attempt counter lives
 * and where the delay can be waited for the same way every other wait in this
 * file is: run the loop until the timer says so. No context to free, no handle
 * to leak, and the return value means what it says. */
typedef struct {
    uv_timer_t timer;
    int elapsed;
} backoff_delay_t;

static void backoff_elapsed(uv_timer_t* handle) {
    backoff_delay_t* d = (backoff_delay_t*)handle->data;
    d->elapsed = 1;
    /* libuv 1.47 has no uv_timer_get_loop(); a uv_timer_t is a uv_handle_t as
     * far as the public API is concerned. */
    uv_stop(uv_handle_get_loop((uv_handle_t*)handle));
}

static void backoff_closed(uv_handle_t* handle) {
    uvrpc_free(handle);
}

/* A callback-facing handle to an async context.
 *
 * A wait can end on its deadline while the transport request is still in
 * flight; the response callback then runs after the caller has freed the
 * context. Handing callbacks a pointer to the context made that a use-after-
 * free, and deferring the free until every callback arrived leaked the context
 * whenever no answer ever came (a silent server).
 *
 * Callbacks get this token instead. The owner sets token->ctx to NULL when it
 * frees the context, so a late response becomes a safe no-op; the token itself
 * outlives only the callbacks that are still holding it. */
typedef struct async_call_token {
    struct uvrpc_async_ctx* ctx;
    int refs;  /* owner + one per in-flight callback */
} async_call_token_t;

static void async_token_unref(async_call_token_t* token) {
    if (token && --token->refs == 0) {
        uvrpc_free(token);
    }
}

/* One await's claim on the shared token.
 *
 * The client keeps a pending slot after its waiter timed out, until the answer
 * arrives or the client's own (usually longer) deadline expires. The callback
 * that slot carries used to write into pending_results[current_call], which by
 * then belongs to the NEXT await -- so a late answer was handed to an
 * unrelated call. Carrying the generation this call was issued under lets the
 * callback recognize itself as stale and drop the answer instead.
 */
typedef struct {
    async_call_token_t* token;
    uint32_t generation;
} async_call_ref_t;

static void async_call_ref_release(void* data) {
    async_call_ref_t* ref = (async_call_ref_t*)data;
    if (!ref) return;
    async_call_token_t* token = ref->token;
    uvrpc_free(ref);
    async_token_unref(token);
}

/* Per-call record passed to concurrent_callback(). Heap-allocated rather than
 * embedded in the context: a late response may arrive after the context was
 * freed, and it reads the index from this block. The callback frees it. */
typedef struct {
    async_call_token_t* token;
    int index;
    /* Which combinator invocation this call belongs to. The slot outlives a
     * timed-out invocation (the client keeps it until the answer), and the
     * next invocation reuses the same index -- without this the old answer
     * lands in the new invocation's results. */
    uint32_t generation;
} concurrent_call_slot_t;

/* Async context structure.
 *
 * pending_results[] is the awaited call's single slot array. It is not a queue:
 * an awaited call blocks until its result is in place, takes it, and clears the
 * slot, so the array is empty between calls. That is why there is no "pending
 * count" here to report -- see the note on uvrpc_async_cancel_all(). */
struct uvrpc_async_ctx {
    uv_loop_t* loop;
    int is_running;
    uvrpc_async_result_t* pending_results[UVRPC_MAX_ASYNC_CALLS];
    int current_call;
    /* Set when the response could not be copied out, so the wait reports a
     * failure instead of timing out with nothing to show. */
    int out_of_memory;
    uint64_t timeout_ms;
    /* A deadline for the next await only, set by uvrpc_async_timeout(). Zero
     * means "use the block's deadline". It is consumed and cleared by the
     * call it was set for, so the block deadline is intact afterwards. */
    uint64_t call_timeout_ms;
    /* Identity of the call currently being waited on. Every await and every
     * combinator invocation takes the next value; a response callback carries
     * the one it was issued under and drops itself when they differ. */
    uint32_t generation;
    /* Heap-allocated, not embedded. uvrpc_async_ctx_free() must be able to run
     * with the timer still armed -- an awaited call can succeed long before the
     * deadline -- and uv_close() only queues the close, so a handle inside this
     * struct would still be on the loop's queue after the struct was freed.
     * Measured: freeing a context whose 60 ms timer had not expired, then
     * letting the loop run, wrote through the freed memory and took the
     * process down. */
    uv_timer_t* timeout_timer;
    int timed_out;

    /* For the concurrent combinators -- uvrpc_async_all(), _any(), _race().
     *
     * concurrent_slots[] carries the one thing concurrent_callback() needs and
     * cannot get anywhere else: which of the N calls this response belongs to.
     * It used to be read from resp->user_data, and that channel is not wired:
     * client_recv_callback() assigns resp.user_data = NULL and nothing in the
     * library ever sets it, so every response arrived claiming index 0. With
     * three calls, one result came back and the other two were overwritten and
     * leaked. Measured: all() over three calls against a service that answered
     * every one returned results[0] set and results[1], results[2] NULL.
     *
     * Each slot is heap-allocated per call and freed by its callback, so a
     * response landing after uvrpc_async_ctx_free() still has valid memory to
     * read. concurrent_active tells a late arrival that nobody is waiting
     * for it any more. */
    int concurrent_active;
    int completed_count;
    uvrpc_async_result_t* concurrent_results[UVRPC_MAX_CONCURRENT_CALLS];
    /* The per-call slots of the running combinator, so a wait that gives up
     * can release the pending requests still holding permits. Cleared as each
     * slot is released; the release hook frees the slot itself. */
    concurrent_call_slot_t* concurrent_slots[UVRPC_MAX_CONCURRENT_CALLS];
    int any_completed;

    /* A response callback can still be holding this pointer after its wait
     * returned on a timeout. Count those holders and postpone the actual free
     * until the last one has run. */
    async_call_token_t* token;
    /* First synchronous refusal in the current combinator. A call that was
     * refused before it entered the transport will never produce a callback. */
    int first_sync_error;
    /* How many calls of the current combinator were refused that way, and
     * which slots hold their synthesized results. A refusal is not an answer:
     * any() must not hand its slot out as the winner, and once every call is
     * refused there is nothing left for the wait to wait for. */
    int refused_count;
    uint8_t concurrent_refused[UVRPC_MAX_CONCURRENT_CALLS];
};

/* End the wait that uvrpc_client_call_async() is running.
 *
 * This used to be a longjmp straight out of the callback, which unwound the C
 * stack through libuv: on the socket transports the response arrives inside
 * uv__read(), and jumping out of it skipped the transport's `uvrpc_free(buf->base)`
 * at the end of on_client_read(). Measured: every await over TCP, IPC or UDP
 * leaked the 64 KB read buffer libuv had just handed the transport. It also
 * skipped the callback's own tail, so nothing else in that path could be relied
 * on either.
 *
 * Stopping the loop instead leaves the callback to return normally: libuv
 * finishes the read, the transport frees its buffer, and the wait in
 * uvrpc_client_call_async() ends because uv_run() came back and the loop
 * condition was re-checked. */
static void wake_waiter(uvrpc_async_ctx_t* ctx) {
    if (ctx->loop) {
        uv_stop(ctx->loop);
    }
}

/* Internal wrapper for response callback */
static void async_response_callback_inner(uvrpc_response_t* resp, void* ctx) {
    uvrpc_async_ctx_t* async_ctx = (uvrpc_async_ctx_t*)ctx;
    
    if (async_ctx->current_call < 0 || async_ctx->current_call >= UVRPC_MAX_ASYNC_CALLS) {
        return;
    }
    
    /* Store result */
    uvrpc_async_result_t* result = uvrpc_alloc(sizeof(uvrpc_async_result_t));
    if (!result) {
        /* Reported through the same flag the wait loop checks, so an allocation
         * failure surfaces as UVRPC_ERROR_NO_MEMORY rather than as success. */
        async_ctx->out_of_memory = 1;
        wake_waiter(async_ctx);
        return;
    }
    
    result->status = resp->status;
    result->msgid = resp->msgid;
    result->error_code = resp->error_code;
    result->user_data = resp->user_data;
    
    if (resp->result && resp->result_size > 0) {
        result->result = uvrpc_alloc(resp->result_size);
        if (result->result) {
            memcpy(result->result, resp->result, resp->result_size);
            result->result_size = resp->result_size;
        } else {
            /* The answer arrived but could not be copied. Reporting OK with
             * an empty result hides it; report it the same way the result
             * object's own allocation failure is reported. */
            uvrpc_free(result);
            async_ctx->out_of_memory = 1;
            wake_waiter(async_ctx);
            return;
        }
    } else {
        result->result = NULL;
        result->result_size = 0;
    }
    
    async_ctx->pending_results[async_ctx->current_call] = result;

    /* The result is in place; end the wait so the caller sees it. */
    wake_waiter(async_ctx);
}

static void async_response_callback(uvrpc_response_t* resp, void* data) {
    async_call_ref_t* ref = (async_call_ref_t*)data;
    if (!ref || !ref->token) return;
    uvrpc_async_ctx_t* owner = ref->token->ctx;  /* NULL if the ctx was freed */
    if (!owner) return;
    /* An answer from a call this context already gave up on: the slot it
     * would land in now belongs to a later await. */
    if (owner->generation != ref->generation) return;
    async_response_callback_inner(resp, owner);
    /* The pending slot's release hook drops the token reference, whether the
     * response arrived or the slot is discarded at teardown. */
}

/* Timeout callback */
static void timeout_callback(uv_timer_t* handle) {
    uvrpc_async_ctx_t* async_ctx = (uvrpc_async_ctx_t*)handle->data;
    if (!async_ctx) return;  /* teardown cleared it */
    async_ctx->timed_out = 1;
    wake_waiter(async_ctx);
}

/* Frees the timer handle once libuv has finished closing it. The handle is
 * heap-allocated rather than embedded in the context precisely so this can
 * happen: uv_close() only queues the close, so the memory has to outlive the
 * call that asked for it. */
static void timeout_timer_closed(uv_handle_t* handle) {
    uvrpc_free(handle);
}

/* Create async context */
uvrpc_async_ctx_t* uvrpc_async_ctx_new(uv_loop_t* loop) {
    if (!loop) return NULL;
    
    uvrpc_async_ctx_t* ctx = uvrpc_alloc(sizeof(uvrpc_async_ctx_t));
    if (!ctx) return NULL;
    
    memset(ctx, 0, sizeof(uvrpc_async_ctx_t));
    ctx->loop = loop;
    ctx->is_running = 0;
    ctx->current_call = -1;
    ctx->timeout_ms = 0;
    ctx->timed_out = 0;

    ctx->token = (async_call_token_t*)uvrpc_alloc(sizeof(async_call_token_t));
    if (!ctx->token) {
        uvrpc_free(ctx);
        return NULL;
    }
    ctx->token->ctx = ctx;
    ctx->token->refs = 1;  /* the owner's reference */

    return ctx;
}

/* Release the context's own memory. Only called once no response callback can
 * still be holding the pointer. */
static void async_ctx_destroy(uvrpc_async_ctx_t* ctx) {
    if (!ctx) return;

    /* Free pending results */
    for (int i = 0; i < UVRPC_MAX_ASYNC_CALLS; i++) {
        if (ctx->pending_results[i]) {
            uvrpc_async_result_free(ctx->pending_results[i]);
            ctx->pending_results[i] = NULL;
        }
    }

    /* Free concurrent results too. A combinator that returned on its deadline
     * leaves the results that did land sitting here, and nothing else in the
     * teardown reached them. */
    for (int i = 0; i < UVRPC_MAX_CONCURRENT_CALLS; i++) {
        if (ctx->concurrent_results[i]) {
            uvrpc_async_result_free(ctx->concurrent_results[i]);
            ctx->concurrent_results[i] = NULL;
        }
    }
    ctx->concurrent_active = 0;
    
    /* The timeout timer may still be armed -- a call that succeeded on its
     * first response leaves the deadline running. Stop it, then hand it to
     * libuv to close; the close callback frees it, which is why it is not part
     * of this allocation. The context's pointer is cleared first so a timer
     * that is already inside its callback cannot reach the freed context. */
    if (ctx->timeout_timer) {
        uv_timer_t* timer = ctx->timeout_timer;
        ctx->timeout_timer = NULL;
        ctx->timed_out = 1;
        uv_timer_stop(timer);
        /* A timer callback already queued for this turn must not reach the
         * context after it is freed. */
        timer->data = NULL;
        uv_close((uv_handle_t*)timer, timeout_timer_closed);
    }
    
    uvrpc_free(ctx);
}

/* Free async context. Invalidate the token first: any response still in
 * flight then sees a NULL context and drops itself. The context memory can go
 * immediately; callbacks only ever touched it through the token. The token
 * lives until the last callback releases its reference. */
void uvrpc_async_ctx_free(uvrpc_async_ctx_t* ctx) {
    if (!ctx) return;
    async_call_token_t* token = ctx->token;
    token->ctx = NULL;
    async_ctx_destroy(ctx);
    async_token_unref(token);
}

/* Execute async block */
int uvrpc_async_exec(uvrpc_async_ctx_t* ctx, uint64_t timeout_ms) {
    if (!ctx || ctx->is_running) return UVRPC_ERROR_INVALID_PARAM;
    
    ctx->is_running = 1;
    ctx->timeout_ms = timeout_ms;
    ctx->timed_out = 0;
    ctx->call_timeout_ms = 0;
    
    /* Start timeout timer if specified */
    if (timeout_ms > 0) {
        /* Re-arm rather than re-init: uv_timer_init() on a live handle is a
         * second initialisation of the same memory, and this context can be
         * re-entered by a second UVRPC_ASYNC block. */
        if (!ctx->timeout_timer) {
            ctx->timeout_timer = (uv_timer_t*)uvrpc_alloc(sizeof(uv_timer_t));
            if (!ctx->timeout_timer) {
                ctx->is_running = 0;
                return UVRPC_ERROR_NO_MEMORY;
            }
            if (uv_timer_init(ctx->loop, ctx->timeout_timer) != 0) {
                uvrpc_free(ctx->timeout_timer);
                ctx->timeout_timer = NULL;
                ctx->is_running = 0;
                return UVRPC_ERROR_IO;
            }
            ctx->timeout_timer->data = ctx;
        } else {
            uv_timer_stop(ctx->timeout_timer);
        }
        uv_timer_start(ctx->timeout_timer, timeout_callback, timeout_ms, 0);
    }
    
    return UVRPC_OK;
}

/* Client call with async/await */
int uvrpc_client_call_async(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                             const char* method, const uint8_t* params,
                             size_t params_size, uvrpc_async_result_t** result) {
    if (!ctx || !client || !method || !result) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    
    if (!ctx->is_running) {
        return UVRPC_ERROR_INVALID_STATE;
    }
    
    /* Find free slot for result */
    int slot = -1;
    for (int i = 0; i < UVRPC_MAX_ASYNC_CALLS; i++) {
        if (ctx->pending_results[i] == NULL) {
            slot = i;
            break;
        }
    }
    
    if (slot < 0) {
        return UVRPC_ERROR_NO_MEMORY;
    }
    
    /* Set current call index. timed_out belongs to this call, not to the whole
     * async block: a timeout on an earlier await used to stay set and make the
     * next call skip its wait loop even though the server answered. */
    ctx->current_call = slot;
    ctx->out_of_memory = 0;
    ctx->timed_out = 0;
    /* Give this await its own full slice of the block deadline. Starting an
     * already-armed timer re-arms it; stopping it here would cancel the
     * deadline uvrpc_async_exec just started.
     *
     * A per-call deadline (uvrpc_async_timeout) wins over the block's for
     * this one call: re-arming with the block's value here silently threw
     * the tighter one away, and the call then waited for the block's. */
    uint64_t deadline_ms =
        ctx->call_timeout_ms > 0 ? ctx->call_timeout_ms : ctx->timeout_ms;
    if (deadline_ms > 0 && ctx->timeout_timer) {
        uv_timer_start(ctx->timeout_timer, timeout_callback, deadline_ms, 0);
    }

    /* Take a token reference before the call: SAMELOOP and INPROC dispatch
     * inline, so the callback can fire and drop it before the call returns.
     * The reference rides on a per-call block, not on the token itself: the
     * callback has to know which await it belongs to. */
    ctx->generation++;
    async_call_ref_t* ref = (async_call_ref_t*)uvrpc_alloc(sizeof(*ref));
    if (!ref) {
        ctx->current_call = -1;
        return UVRPC_ERROR_NO_MEMORY;
    }
    ref->token = ctx->token;
    ref->generation = ctx->generation;
    ctx->token->refs++;
    int call_status = uvrpc_client_call_with_release(
        client, method, params, params_size, async_response_callback, ref,
        async_call_ref_release);
    if (call_status != UVRPC_OK) {
        async_call_ref_release(ref);  /* no pending slot took the reference */
        ctx->current_call = -1;
        return call_status;
    }

    /* Run the loop until the response lands, the deadline expires, or there is
     * nothing left that could produce either.
     *
     * UV_RUN_ONCE, not UV_RUN_DEFAULT. DEFAULT does not return until the loop
     * has no referenced handles left, and a connected client holds one for as
     * long as it is connected -- so over any socket transport the loop
     * condition below would never be re-checked. ONCE returns after each batch
     * of events. The INPROC demos worked either way because that transport
     * holds no socket handle, which is why the defect survived.
     *
     * ran == 0 means the loop has nothing left to do, so the response cannot
     * arrive; continuing would spin. */
    while (ctx->pending_results[slot] == NULL && !ctx->timed_out &&
           !ctx->out_of_memory) {
        if (uv_run(ctx->loop, UV_RUN_ONCE) == 0) {
            break;
        }
    }

    ctx->current_call = -1;

    if (ctx->out_of_memory) {
        ctx->out_of_memory = 0;
        return UVRPC_ERROR_NO_MEMORY;
    }

    if (ctx->pending_results[slot] == NULL) {
        /* Stop the timer but leave the handle open: it belongs to the context
         * and is released by uvrpc_async_ctx_free(). */
        if (ctx->timeout_timer) {
            uv_timer_stop(ctx->timeout_timer);
        }
        /* The wait is over but the request may still be in flight. Its slot
         * holds a concurrency permit and an armed callback that this context
         * will never read: release it now instead of at the client's own,
         * much later, deadline. The per-call ref is the identity, so no other
         * call's slot is touched -- and the late answer is dropped because
         * nothing routes it any more. */
        uvrpc_client_cancel_pending(client, ref);
        return UVRPC_ERROR_TIMEOUT;
    }

    /* This call finished before the deadline. Stop the shared timer so the
     * next await gets its own full slice instead of inheriting what is left. */
    if (ctx->timeout_timer) {
        uv_timer_stop(ctx->timeout_timer);
    }
    ctx->timed_out = 0;

    *result = ctx->pending_results[slot];
    ctx->pending_results[slot] = NULL;

    return UVRPC_OK;
}

/* Free async result */
void uvrpc_async_result_free(uvrpc_async_result_t* result) {
    if (!result) return;
    
    if (result->result) {
        uvrpc_free(result->result);
    }
    
    uvrpc_free(result);
}

/* A synchronous call refusal never produces a response callback, so the
 * combinator would wait for a result that cannot arrive. Record the refusal
 * first -- the accounting that ends the wait and reports the error must not
 * depend on an allocation -- then synthesize a result in the same slot the
 * callback would have used, so teardown has something to release. */
static void async_note_failure(uvrpc_async_ctx_t* ctx, int index, int status) {
    if (index < 0 || index >= UVRPC_MAX_CONCURRENT_CALLS) return;
    ctx->concurrent_refused[index] = 1;
    ctx->refused_count++;
    if (ctx->first_sync_error == 0) ctx->first_sync_error = status;

    uvrpc_async_result_t* result = uvrpc_alloc(sizeof(uvrpc_async_result_t));
    if (!result) return;
    memset(result, 0, sizeof(uvrpc_async_result_t));
    result->status = status;
    result->error_code = status;
    ctx->concurrent_results[index] = result;
    /* Do not count this as a delivered answer: an unconnected client is the
     * fixture's "nobody will answer" case, and a combinator with a deadline
     * must still give up on it rather than report OK. */
}

static void async_release_concurrent_results(uvrpc_async_ctx_t* ctx) {
    for (int i = 0; i < UVRPC_MAX_CONCURRENT_CALLS; i++) {
        if (ctx->concurrent_results[i]) {
            uvrpc_async_result_free(ctx->concurrent_results[i]);
            ctx->concurrent_results[i] = NULL;
        }
    }
}

/* Release every call this combinator invocation left in flight. Their answers
 * are dropped from here on (concurrent_active is cleared first), and each slot
 * otherwise holds a concurrency permit until the client's own deadline. */
static void concurrent_cancel_slots(uvrpc_async_ctx_t* ctx,
                                    uvrpc_client_t** clients, int count) {
    for (int i = 0; i < count; i++) {
        if (ctx->concurrent_slots[i]) {
            uvrpc_client_cancel_pending(clients[i], ctx->concurrent_slots[i]);
            ctx->concurrent_slots[i] = NULL;
        }
    }
}

/* Callback for the concurrent combinators.
 *
 * `data` is a concurrent_call_slot_t holding the token and the index: the
 * token tells us whether the context is still alive, and the slot which of
 * the N calls this response answers. resp->user_data is always NULL, so the
 * index cannot be carried there.
 */
static void concurrent_callback_inner(uvrpc_response_t* resp, void* data) {
    concurrent_call_slot_t* slot = (concurrent_call_slot_t*)data;
    if (!slot || !slot->token || !slot->token->ctx) return;

    uvrpc_async_ctx_t* async_ctx = slot->token->ctx;
    int index = slot->index;

    /* An answer from a previous combinator invocation: its slot was kept by
     * the client after the wait gave up, and this invocation reuses the same
     * index. Dropping it is what keeps one invocation's answer out of the
     * next one's results. */
    if (slot->generation != async_ctx->generation) return;

    /* A response that outlived its combinator. The caller already returned on
     * its deadline and the results array it was handed has been taken apart, so
     * this answer has nowhere to go. Dropping it here is what keeps the slots
     * reusable: without this check the late arrival lands in a slot the next
     * combinator owns. */
    if (!async_ctx->concurrent_active) return;

    /* The index comes from our own slot array, but a corrupt frame or a
     * mismatched library could still put this out of range, and the write below
     * is unchecked. */
    if (index < 0 || index >= UVRPC_MAX_CONCURRENT_CALLS) return;

    /* A stream chunk is not a completed call. all() waits for `count`
     * completed calls and any() hands out a finished answer, so storing a
     * "more" frame here made one streaming call satisfy all() on its own --
     * it returned OK with the other slots still NULL. Error frames are final
     * answers, so only RESPONSE and RESPONSE_ERROR pass. */
    if (resp->frame_type != UVRPC_FRAME_TYPE_RESPONSE &&
        resp->frame_type != UVRPC_FRAME_TYPE_RESPONSE_ERROR) {
        return;
    }

    /* A second answer for a slot that already has one: the first wins, and the
     * second is freed rather than left to leak. */
    if (async_ctx->concurrent_results[index]) {
        uvrpc_async_result_free(async_ctx->concurrent_results[index]);
    }

    uvrpc_async_result_t* result = uvrpc_alloc(sizeof(uvrpc_async_result_t));
    if (!result) {
        /* Same rule as a synchronous refusal: a call that cannot produce an
         * answer must still end the wait. Returning silently left all()/any()
         * waiting for a slot that could never be filled -- until the deadline,
         * or forever when none was given. */
        async_ctx->out_of_memory = 1;
        wake_waiter(async_ctx);
        return;
    }

    result->status = resp->status;
    result->msgid = resp->msgid;
    result->error_code = resp->error_code;
    
    if (resp->result && resp->result_size > 0) {
        result->result = uvrpc_alloc(resp->result_size);
        if (result->result) {
            memcpy(result->result, resp->result, resp->result_size);
            result->result_size = resp->result_size;
        } else {
            /* The answer arrived but could not be copied. Do not store a
             * half-filled result that reads as an empty success. */
            uvrpc_free(result);
            async_ctx->out_of_memory = 1;
            wake_waiter(async_ctx);
            return;
        }
    } else {
        result->result = NULL;
        result->result_size = 0;
    }
    
    async_ctx->concurrent_results[index] = result;
    async_ctx->completed_count++;

    /* For any(): the first one to land ends the wait. Stopping the loop rather
     * than longjmp-ing for the reason on wake_waiter -- this callback also runs
     * inside libuv's read path. */
    if (!async_ctx->any_completed) {
        async_ctx->any_completed = 1;
        wake_waiter(async_ctx);
    }
}

static void concurrent_callback(uvrpc_response_t* resp, void* data) {
    concurrent_call_slot_t* slot = (concurrent_call_slot_t*)data;
    if (slot) {
        concurrent_callback_inner(resp, data);
    }
    /* Slot release frees the slot and drops the token reference. */
}

static void concurrent_slot_release(void* data) {
    concurrent_call_slot_t* slot = (concurrent_call_slot_t*)data;
    if (!slot) return;
    async_call_token_t* token = slot->token;
    uvrpc_free(slot);
    async_token_unref(token);
}

/* A one-shot deadline for the concurrent combinators.
 *
 * Heap-allocated with the flag beside the handle, and released by the close
 * callback. These used to be a bare `uv_timer_t` on the stack with a separate
 * `int timed_out`: uv_close() only queues the close, so the loop touched that
 * dead frame on its next iteration. */
typedef struct {
    uv_timer_t timer;
    int timed_out;
} combinator_deadline_t;

static void deadline_fired(uv_timer_t* handle) {
    combinator_deadline_t* d = (combinator_deadline_t*)handle->data;
    d->timed_out = 1;
}

static void deadline_closed(uv_handle_t* handle) {
    uvrpc_free(handle);
}

/* Arms the deadline for one combinator invocation.
 *
 * Returns UVRPC_OK with *out NULL when no timeout was asked for (wait
 * indefinitely), UVRPC_OK with a live deadline otherwise, and an error when a
 * requested deadline could not be armed. The error matters: degrading to "no
 * deadline" turned an allocation failure into a wait nothing could end -- the
 * client connection keeps the loop alive -- which is the silent hang the
 * timeout exists to prevent. */
static int deadline_start(uv_loop_t* loop, uint64_t timeout_ms,
                          combinator_deadline_t** out) {
    *out = NULL;
    if (timeout_ms == 0) {
        return UVRPC_OK;
    }
    combinator_deadline_t* d =
        (combinator_deadline_t*)uvrpc_alloc(sizeof(combinator_deadline_t));
    if (!d) {
        return UVRPC_ERROR_NO_MEMORY;
    }
    if (uv_timer_init(loop, &d->timer) != 0) {
        uvrpc_free(d);
        return UVRPC_ERROR_IO;
    }
    d->timed_out = 0;
    d->timer.data = d;
    uv_timer_start(&d->timer, deadline_fired, timeout_ms, 0);
    *out = d;
    return UVRPC_OK;
}

/* Read the flag before stopping: after deadline_stop() the struct is queued for
 * free, so touching it again is a use-after-free waiting for the next loop
 * iteration. */
static int deadline_stop(combinator_deadline_t* d) {
    if (!d) {
        return 0;
    }
    int timed_out = d->timed_out;
    uv_timer_stop(&d->timer);
    uv_close((uv_handle_t*)&d->timer, deadline_closed);
    return timed_out;
}

/* Promise.all - wait for all concurrent calls to complete */
int uvrpc_async_all(uvrpc_async_ctx_t* ctx,
                     uvrpc_client_t** clients,
                     const char** methods,
                     const uint8_t** params_array,
                     size_t* params_sizes,
                     uvrpc_async_result_t*** results,
                     int count,
                     uint64_t timeout_ms) {
    if (!ctx || !clients || !methods || !params_array || !params_sizes || !results) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    
    if (count <= 0 || count > UVRPC_MAX_CONCURRENT_CALLS) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    
    /* Initialize concurrent state. */
    ctx->completed_count = 0;
    ctx->first_sync_error = 0;
    ctx->any_completed = 0;
    ctx->concurrent_active = 1;
    ctx->refused_count = 0;
    ctx->out_of_memory = 0;
    /* Every call below -- and every straggler of a previous invocation --
     * is told which invocation it belongs to. */
    ctx->generation++;
    memset(ctx->concurrent_refused, 0, sizeof(ctx->concurrent_refused));
    for (int i = 0; i < UVRPC_MAX_CONCURRENT_CALLS; i++) {
        /* Free rather than null: a response that landed after a previous
         * combinator timed out is still here, and nulling would drop it. */
        if (ctx->concurrent_results[i]) {
            uvrpc_async_result_free(ctx->concurrent_results[i]);
            ctx->concurrent_results[i] = NULL;
        }
    }
    
    /* Setup timeout */
    combinator_deadline_t* deadline = NULL;
    int deadline_status = deadline_start(ctx->loop, timeout_ms, &deadline);
    if (deadline_status != UVRPC_OK) {
        return deadline_status;
    }

    /* Start all concurrent calls. Reference before the call for the same
     * inline-dispatch reason as uvrpc_client_call_async(). */
    for (int i = 0; i < count; i++) {
        concurrent_call_slot_t* slot =
            (concurrent_call_slot_t*)uvrpc_alloc(sizeof(concurrent_call_slot_t));
        if (!slot) {
            async_note_failure(ctx, i, UVRPC_ERROR_NO_MEMORY);
            continue;
        }
        slot->token = ctx->token;
        slot->index = i;
        slot->generation = ctx->generation;
        ctx->token->refs++;
        int call_status = uvrpc_client_call_with_release(
            clients[i], methods[i], params_array[i], params_sizes[i],
            concurrent_callback, slot, concurrent_slot_release);
        if (call_status != UVRPC_OK) {
            /* No pending slot took the reference or the slot. */
            async_token_unref(ctx->token);
            uvrpc_free(slot);
            async_note_failure(ctx, i, call_status);
        } else {
            ctx->concurrent_slots[i] = slot;
        }
    }
    
    /* Wait for all to complete. UV_RUN_ONCE returns after each batch of
     * events; DEFAULT would not return at all while any client is connected.
     * A refused call never completes, so once every call has been refused the
     * wait is over -- the error below is the answer. Without that clause the
     * loop waited for a deadline that may not exist while any other handle
     * kept the loop alive. */
    while (ctx->completed_count < count && ctx->refused_count < count &&
           !ctx->out_of_memory && !(deadline && deadline->timed_out)) {
        if (uv_run(ctx->loop, UV_RUN_ONCE) == 0) {
            break;
        }
    }

    int timed_out = deadline_stop(deadline);

    /* Whatever is still armed is answered after this returns, and those answers
     * have nowhere to go -- so disarm the slots before leaving, which is what
     * makes concurrent_callback() drop them. */
    ctx->concurrent_active = 0;
    /* Release the calls still in flight: their answers are dropped from here
     * on, and each slot holds a concurrency permit until the client's own
     * (usually much longer) deadline otherwise. */
    concurrent_cancel_slots(ctx, clients, count);

    /* A local allocation failure is a definite event: report it, don't turn it
     * into a timeout (which would also have been the old, silent outcome). */
    if (ctx->out_of_memory) {
        ctx->out_of_memory = 0;
        async_release_concurrent_results(ctx);
        return UVRPC_ERROR_NO_MEMORY;
    }

    if (timed_out) {
        /* The results that did land before the deadline were never handed to
         * anyone, and nothing else would free them: this used to return without
         * touching them. */
        async_release_concurrent_results(ctx);
        return UVRPC_ERROR_TIMEOUT;
    }

    /* A call refused synchronously never had a callback, so returning OK here
     * would hand the caller an array of NULL results. */
    if (ctx->first_sync_error) {
        int err = ctx->first_sync_error;
        async_release_concurrent_results(ctx);
        return err;
    }
    
    /* Allocate results array */
    *results = uvrpc_alloc(sizeof(uvrpc_async_result_t*) * count);
    if (!*results) {
        return UVRPC_ERROR_NO_MEMORY;
    }
    
    for (int i = 0; i < count; i++) {
        (*results)[i] = ctx->concurrent_results[i];
        ctx->concurrent_results[i] = NULL;
    }
    
    return UVRPC_OK;
}

/* Promise.any - wait for any one concurrent call to complete */
int uvrpc_async_any(uvrpc_async_ctx_t* ctx,
                     uvrpc_client_t** clients,
                     const char** methods,
                     const uint8_t** params_array,
                     size_t* params_sizes,
                     uvrpc_async_result_t** result,
                     int* completed_index,
                     int count,
                     uint64_t timeout_ms) {
    if (!ctx || !clients || !methods || !params_array || !params_sizes || !result ||
        !completed_index) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    
    if (count <= 0 || count > UVRPC_MAX_CONCURRENT_CALLS) {
        return UVRPC_ERROR_INVALID_PARAM;
    }
    
    /* Initialize concurrent state. Slots are heap-allocated per call. */
    ctx->completed_count = 0;
    ctx->first_sync_error = 0;
    ctx->any_completed = 0;
    ctx->concurrent_active = 1;
    ctx->refused_count = 0;
    ctx->out_of_memory = 0;
    /* Every call below -- and every straggler of a previous invocation --
     * is told which invocation it belongs to. */
    ctx->generation++;
    memset(ctx->concurrent_refused, 0, sizeof(ctx->concurrent_refused));
    for (int i = 0; i < UVRPC_MAX_CONCURRENT_CALLS; i++) {
        if (ctx->concurrent_results[i]) {
            uvrpc_async_result_free(ctx->concurrent_results[i]);
            ctx->concurrent_results[i] = NULL;
        }
    }
    
    /* Setup timeout */
    combinator_deadline_t* deadline = NULL;
    int deadline_status = deadline_start(ctx->loop, timeout_ms, &deadline);
    if (deadline_status != UVRPC_OK) {
        return deadline_status;
    }

    /* Start all concurrent calls. Reference before the call for the same
     * inline-dispatch reason as uvrpc_client_call_async(). */
    for (int i = 0; i < count; i++) {
        concurrent_call_slot_t* slot =
            (concurrent_call_slot_t*)uvrpc_alloc(sizeof(concurrent_call_slot_t));
        if (!slot) {
            async_note_failure(ctx, i, UVRPC_ERROR_NO_MEMORY);
            continue;
        }
        slot->token = ctx->token;
        slot->index = i;
        slot->generation = ctx->generation;
        ctx->token->refs++;
        int call_status = uvrpc_client_call_with_release(
            clients[i], methods[i], params_array[i], params_sizes[i],
            concurrent_callback, slot, concurrent_slot_release);
        if (call_status != UVRPC_OK) {
            /* No pending slot took the reference or the slot. */
            async_token_unref(ctx->token);
            uvrpc_free(slot);
            async_note_failure(ctx, i, call_status);
        } else {
            ctx->concurrent_slots[i] = slot;
        }
    }

    /* Wait for any to complete. UV_RUN_ONCE, not DEFAULT -- see the note in
     * uvrpc_client_call_async(): DEFAULT does not return while a client
     * connection is still open. A refused call is not something to wait for:
     * when every call was refused the deadline (which may not exist) is not
     * what ends the wait. */
    while (!ctx->any_completed && ctx->refused_count < count &&
           !ctx->out_of_memory && !(deadline && deadline->timed_out)) {
        if (uv_run(ctx->loop, UV_RUN_ONCE) == 0) {
            break;
        }
    }

    /* The deadline is released exactly once, whichever way this left. */
    int timed_out = deadline_stop(deadline);

    /* Disarm the slots: the losers of this race are answered after this returns
     * and their results belong to nobody. */
    ctx->concurrent_active = 0;
    /* Release the calls still in flight: their answers are dropped from here
     * on, and each slot holds a concurrency permit until the client's own
     * (usually much longer) deadline otherwise. */
    concurrent_cancel_slots(ctx, clients, count);

    /* A local allocation failure is a definite event: report it, don't turn it
     * into a timeout (which would also have been the old, silent outcome). */
    if (ctx->out_of_memory) {
        ctx->out_of_memory = 0;
        async_release_concurrent_results(ctx);
        return UVRPC_ERROR_NO_MEMORY;
    }

    if (timed_out) {
        /* Nothing is handed out on this path, so every result that landed is
         * released here -- this used to return without touching them. */
        async_release_concurrent_results(ctx);
        return UVRPC_ERROR_TIMEOUT;
    }

    /* A refused call is only fatal when nobody answered at all. If a live call
     * won the race, hand its result over and let the loser be released below. */
    if (ctx->first_sync_error && !ctx->any_completed) {
        int err = ctx->first_sync_error;
        async_release_concurrent_results(ctx);
        return err;
    }

    /* Hand out the winner, and take it out of the array so the sweep below
     * cannot release it. A refused call has a synthesized result in its slot
     * for teardown, but it is not an answer and must not win: doing so
     * reported UVRPC_OK for a call that never ran, and released the real
     * answer as a loser. */
    int winner = -1;
    for (int i = 0; i < count; i++) {
        if (ctx->concurrent_results[i] && !ctx->concurrent_refused[i]) {
            *result = ctx->concurrent_results[i];
            *completed_index = i;
            ctx->concurrent_results[i] = NULL;
            winner = i;
            break;
        }
    }

    /* Release the losers. Several calls are in flight by construction, and only
     * one answer can be handed out; the rest were leaked here on both paths. */
    for (int i = 0; i < count; i++) {
        if (i == winner) continue;
        if (ctx->concurrent_results[i]) {
            uvrpc_async_result_free(ctx->concurrent_results[i]);
            ctx->concurrent_results[i] = NULL;
        }
    }

    if (winner >= 0) {
        return UVRPC_OK;
    }

    /* Nothing completed and no deadline expired: the loop ran out of work. */
    return UVRPC_ERROR_TIMEOUT;
}

/* Run the loop for `delay_ms`. Returns 0 if the delay could not be set up, in
 * which case the caller should give up rather than retry immediately -- a retry
 * with no delay is a hot loop against a server that is already failing. */
static int wait_backoff(uv_loop_t* loop, uint64_t delay_ms) {
    if (delay_ms == 0) {
        return 1;
    }

    backoff_delay_t* d = (backoff_delay_t*)uvrpc_alloc(sizeof(backoff_delay_t));
    if (!d) {
        return 0;
    }
    if (uv_timer_init(loop, &d->timer) != 0) {
        uvrpc_free(d);
        return 0;
    }
    d->elapsed = 0;
    d->timer.data = d;
    uv_timer_start(&d->timer, backoff_elapsed, delay_ms, 0);

    while (!d->elapsed) {
        if (uv_run(loop, UV_RUN_ONCE) == 0) {
            break;  /* nothing left to run: the timer cannot fire */
        }
    }

    /* Stop and close, and let the close callback free it: uv_close() only queues
     * the work, so freeing here would leave the handle on the loop's queue. */
    uv_timer_stop(&d->timer);
    uv_close((uv_handle_t*)&d->timer, backoff_closed);
    return d->elapsed;
}

/* How long to wait before each attempt. Two policies share one loop: a fixed
 * delay, and exponential backoff. Returning 0 means do not retry. */
typedef uint64_t (*retry_delay_fn)(int attempt, void* user);

static uint64_t retry_constant_delay(int attempt, void* user) {
    (void)attempt;
    return *(uint64_t*)user;
}

/* The shared retry loop.
 *
 * The status returned is the one the caller cares about: UVRPC_OK only when a
 * call completed AND carried no error code. uvrpc_client_call_async() returns
 * UVRPC_OK for a call the server answered with an error frame, so taking its
 * return value on its own would report success for a service that is failing. */
static int retry_loop(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                      const char* method, const uint8_t* params,
                      size_t params_size, uvrpc_async_result_t** result,
                      int max_retries, retry_delay_fn delay_for, void* user) {
    /* What to report if every attempt fails. Kept as two values because a
     * rejected call and an answered-but-erroneous one are different pieces of
     * information and the caller needs the more specific one. */
    int last_call_status = UVRPC_ERROR;
    int32_t last_error_code = 0;

    for (int attempt = 0; attempt <= max_retries; attempt++) {
        int call_status = uvrpc_client_call_async(ctx, client, method, params,
                                                  params_size, result);

        if (call_status == UVRPC_OK && *result) {
            if ((*result)->error_code == 0) {
                return UVRPC_OK;
            }
            /* The call worked; the service answered with an error. */
            last_call_status = UVRPC_OK;
            last_error_code = (*result)->error_code;
        } else {
            last_call_status = call_status;
            last_error_code = 0;
        }

        if (*result) {
            uvrpc_async_result_free(*result);
            *result = NULL;
        }

        if (attempt == max_retries) {
            break;
        }

        uint64_t delay_ms = delay_for(attempt, user);
        if (delay_ms == 0) {
            break;  /* no retry was wanted */
        }
        if (!wait_backoff(ctx->loop, delay_ms)) {
            /* The delay could not be set up, or the loop had nothing left to
             * run it on. Stop rather than hammer the remaining attempts. */
            break;
        }
    }

    if (last_call_status != UVRPC_OK) {
        return last_call_status;
    }
    return last_error_code != 0 ? last_error_code : UVRPC_ERROR;
}

/* Promise.retry - retry failed calls */
int uvrpc_async_retry(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                       const char* method, const uint8_t* params,
                       size_t params_size, uvrpc_async_result_t** result,
                       int max_retries, uint64_t retry_delay_ms) {
    if (!ctx || !client || !method || !result) {
        return UVRPC_ERROR_INVALID_PARAM;
    }

    if (max_retries < 0) max_retries = 3;

    /* The context has to be in a running block: uvrpc_client_call_async()
     * rejects the call otherwise, and a rejected call is not a server failure,
     * so retrying it would just burn the attempts. */
    if (!ctx->is_running) {
        return UVRPC_ERROR_INVALID_STATE;
    }

    return retry_loop(ctx, client, method, params, params_size, result,
                      max_retries, retry_constant_delay, &retry_delay_ms);
}

/* Single-call timeout for one awaited call (Promise.timeout).
 *
 * The context has to be inside a running UVRPC_ASYNC block, the same
 * requirement uvrpc_client_call_async() has -- this arms the block's deadline
 * and then makes the call. */
int uvrpc_async_timeout(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                         const char* method, const uint8_t* params,
                         size_t params_size, uvrpc_async_result_t** result,
                         uint64_t timeout_ms) {
    if (!ctx || !client || !method || !result) {
        return UVRPC_ERROR_INVALID_PARAM;
    }

    /* The context has to be in a running block. uvrpc_client_call_async()
     * rejects the call otherwise, and this function used to arm the deadline
     * first and then fail with a bare UVRPC_ERROR -- so the caller got an
     * unrelated error code and a timer running for a call that never happened.
     * uvrpc_async_retry() checks this and says INVALID_STATE; matching it is
     * what makes the two look like one API. */
    if (!ctx->is_running) {
        return UVRPC_ERROR_INVALID_STATE;
    }

    /* Setup timeout. Same handle uvrpc_async_exec() arms: re-arm it rather than
     * uv_timer_init()ing it again, which would initialise live memory a second
     * time. */
    if (timeout_ms > 0) {
        if (!ctx->timeout_timer) {
            ctx->timeout_timer = (uv_timer_t*)uvrpc_alloc(sizeof(uv_timer_t));
            if (!ctx->timeout_timer) {
                return UVRPC_ERROR_NO_MEMORY;
            }
            if (uv_timer_init(ctx->loop, ctx->timeout_timer) != 0) {
                uvrpc_free(ctx->timeout_timer);
                ctx->timeout_timer = NULL;
                return UVRPC_ERROR_IO;
            }
            ctx->timeout_timer->data = ctx;
        } else {
            uv_timer_stop(ctx->timeout_timer);
        }
        ctx->timed_out = 0;
        uv_timer_start(ctx->timeout_timer, timeout_callback, timeout_ms, 0);
    }

    /* Make the call. It runs its own wait and reports the deadline itself, so
     * there is nothing to jump back to here. The per-call deadline is handed
     * to uvrpc_client_call_async(), which re-arms the timer itself -- setting
     * it here and letting the call re-arm with the block's value was the bug
     * this field fixes. */
    ctx->call_timeout_ms = timeout_ms;
    int status = uvrpc_client_call_async(ctx, client, method, params, params_size, result);
    ctx->call_timeout_ms = 0;
    /* A call that never started (no slot, bad state) leaves the timer armed
     * for a wait that is not happening; the next await would inherit it. */
    if (status != UVRPC_OK && ctx->timeout_timer) {
        uv_timer_stop(ctx->timeout_timer);
    }
    return status;
}

/* The exponential-backoff delay policy for retry_loop(). */
typedef struct {
    uint64_t initial_delay_ms;
    double multiplier;
} backoff_policy_t;

static uint64_t backoff_delay(int attempt, void* user) {
    backoff_policy_t* p = (backoff_policy_t*)user;
    /* attempt here is the number of failures so far, so the first delay is the
     * initial one. */
    double factor = pow(p->multiplier, (double)attempt);
    return (uint64_t)((double)p->initial_delay_ms * factor);
}

/* Promise.retry with exponential backoff */
int uvrpc_async_retry_with_backoff(uvrpc_async_ctx_t* ctx, uvrpc_client_t* client,
                                   const char* method, const uint8_t* params,
                                   size_t params_size, uvrpc_async_result_t** result,
                                   int max_retries, uint64_t initial_delay_ms,
                                   double backoff_multiplier) {
    if (!ctx || !client || !method || !result) {
        return UVRPC_ERROR_INVALID_PARAM;
    }

    if (max_retries < 0) max_retries = 3;
    if (initial_delay_ms == 0) initial_delay_ms = 100;
    if (backoff_multiplier < 1.0) backoff_multiplier = 2.0;

    /* See uvrpc_async_retry(): a context outside a running block would have
     * every attempt rejected for a reason retrying cannot fix. */
    if (!ctx->is_running) {
        return UVRPC_ERROR_INVALID_STATE;
    }

    backoff_policy_t policy;
    policy.initial_delay_ms = initial_delay_ms;
    policy.multiplier = backoff_multiplier;

    return retry_loop(ctx, client, method, params, params_size, result,
                      max_retries, backoff_delay, &policy);
}

/* uvrpc_async_race() -- declared in the header with no definition anywhere in
 * the library until now. Same signature and behaviour as uvrpc_async_any(). */
int uvrpc_async_race(uvrpc_async_ctx_t* ctx,
                     uvrpc_client_t** clients,
                     const char** methods,
                     const uint8_t** params_array,
                     size_t* params_sizes,
                     uvrpc_async_result_t** result,
                     int* completed_index,
                     int count,
                     uint64_t timeout_ms) {
    return uvrpc_async_any(ctx, clients, methods, params_array, params_sizes,
                           result, completed_index, count, timeout_ms);
}

/* Abandon the current async block: stop the deadline and reset it.
 *
 * This cannot cancel work in flight, and the pending_results sweep below cannot
 * either: an awaited call blocks until it has answered or its deadline expired,
 * so every slot is clear by the time a caller can reach this. The sweep is
 * kept only as teardown symmetry with uvrpc_async_ctx_free(), which has the
 * same loop over the same field.
 *
 * Do not call this from inside a response callback. That callback runs within
 * the wait loop, which is about to read the slot this would free. */
int uvrpc_async_cancel_all(uvrpc_async_ctx_t* ctx) {
    if (!ctx) return UVRPC_ERROR_INVALID_PARAM;

    /* Stop the timeout timer if it is armed. Do not close it: abandoning a block
     * is not the same as tearing the context down, and the next UVRPC_ASYNC
     * block re-arms this same handle. It is closed by uvrpc_async_ctx_free(). */
    if (ctx->timeout_timer) {
        uv_timer_stop(ctx->timeout_timer);
        ctx->timed_out = 1;
    }

    for (int i = 0; i < UVRPC_MAX_ASYNC_CALLS; i++) {
        if (ctx->pending_results[i]) {
            uvrpc_async_result_free(ctx->pending_results[i]);
            ctx->pending_results[i] = NULL;
        }
    }

    ctx->current_call = -1;
    ctx->is_running = 0;

    return UVRPC_OK;
}
