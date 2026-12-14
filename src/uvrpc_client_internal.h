/**
 * @file uvrpc_client_internal.h
 * @brief Library-internal client entry points.
 *
 * uvrpc_async.c registers response callbacks whose user data owns resources
 * (the token used to reach the async context). Those resources must be
 * released exactly once, whether the response arrives normally or the pending
 * slot is discarded at teardown. The client already owns the slot, so it is
 * the right place to run that release.
 */
#ifndef UVRPC_CLIENT_INTERNAL_H
#define UVRPC_CLIENT_INTERNAL_H

#include "../include/uvrpc.h"

/* Same as uvrpc_client_call(), plus a release hook attached to the pending
 * slot. Called exactly once when that slot is released (response received or
 * client torn down), with the same ctx that was passed in. */
int uvrpc_client_call_with_release(uvrpc_client_t* client, const char* method,
                                   const uint8_t* params, size_t params_size,
                                   uvrpc_callback_t callback, void* ctx,
                                   void (*release)(void* ctx));

#endif /* UVRPC_CLIENT_INTERNAL_H */
