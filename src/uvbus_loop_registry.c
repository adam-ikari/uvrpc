/**
 * @file uvbus_loop_registry.c
 * @brief Public entry points for the INPROC/SAMELOOP registry.
 */

#include "uvbus_loop_registry.h"

uvbus_loop_registry_t* uvbus_loop_registry_new(void) {
    uvbus_loop_registry_t* reg =
        (uvbus_loop_registry_t*)uvrpc_alloc(sizeof(uvbus_loop_registry_t));
    if (!reg) {
        UVBUS_LOG_ERROR("failed to allocate loop registry");
        return NULL;
    }
    reg->magic = UVBUS_LOOP_REGISTRY_MAGIC;
    reg->refcount = 1;
    reg->inproc_endpoints = NULL;
    reg->sameloop_servers = NULL;
    return reg;
}

void uvbus_loop_registry_free(uvbus_loop_registry_t* reg) {
    /* The caller owns exactly one reference; transports retain their own. Go
     * through the same release path so an early free only drops this reference
     * instead of pulling the object out from under a live transport. */
    uvbus_loop_registry_release(reg);
}
