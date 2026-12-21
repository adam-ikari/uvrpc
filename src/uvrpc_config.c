/**
 * @file uvrpc_config.c
 * @brief UVRPC Configuration Management
 * 
 * Provides functions for creating, configuring, and freeing UVRPC
 * configuration structures.
 * 
 * @author UVRPC Team
 * @date 2026
 * @version 1.0
 */

#include "../include/uvrpc.h"
#include "../include/uvbus.h"
#include "../include/uvrpc_allocator.h"
#include <stdlib.h>
#include <string.h>

uvrpc_config_t* uvrpc_config_new(void) {
    uvrpc_config_t* config = (uvrpc_config_t*)uvrpc_calloc(1, sizeof(uvrpc_config_t));
    if (!config) return NULL;

    config->loop = NULL;
    config->address = NULL;
    config->transport = UVBUS_TRANSPORT_TCP;  /* Default to TCP */
    config->max_concurrent = UVRPC_MAX_CONCURRENT_REQUESTS;
    config->max_pending_callbacks = UVRPC_DEFAULT_PENDING_CALLBACKS;  /* Use default instead of compile-time constant */
    config->timeout_ms = UVRPC_DEFAULT_TIMEOUT_MS;
    config->msgid_offset = 0;  /* Default: 0 = auto-assign */

    return config;
}

void uvrpc_config_free(uvrpc_config_t* config) {
    if (!config) return;

    if (config->address) {
        uvrpc_free(config->address);
    }

    uvrpc_free(config);
}

uvrpc_config_t* uvrpc_config_set_loop(uvrpc_config_t* config, uv_loop_t* loop) {
    if (!config) return NULL;
    config->loop = loop;
    return config;
}

uvrpc_config_t* uvrpc_config_set_loop_registry(uvrpc_config_t* config, uvbus_loop_registry_t* registry) {
    if (!config) return NULL;
    config->registry = registry;
    return config;
}

uvrpc_config_t* uvrpc_config_set_address(uvrpc_config_t* config, const char* address) {
    if (!config || !address) return NULL;

    /* Allocate first, replace after: freeing the old address before knowing
     * the new one can be had left a failed setter with no address at all,
     * discarding a configuration that was still perfectly usable. */
    char* copy = uvrpc_strdup(address);
    if (!copy) {
        return NULL;
    }

    if (config->address) {
        uvrpc_free(config->address);
    }
    config->address = copy;

    /* Auto-detect transport type from address prefix */
    if (strncmp(address, "inproc://", 9) == 0) {
        config->transport = UVBUS_TRANSPORT_INPROC;
    } else if (strncmp(address, "ipc://", 6) == 0) {
        config->transport = UVBUS_TRANSPORT_IPC;
    } else if (strncmp(address, "tcp://", 6) == 0) {
        config->transport = UVBUS_TRANSPORT_TCP;
    } else if (strncmp(address, "udp://", 6) == 0) {
        config->transport = UVBUS_TRANSPORT_UDP;
    } else if (strncmp(address, "sameloop://", 11) == 0) {
        config->transport = UVBUS_TRANSPORT_SAMELOOP;
    }
    /* For addresses without prefix, keep the current/transport default */

    return config;
}

uvrpc_config_t* uvrpc_config_set_transport(uvrpc_config_t* config, uvbus_transport_type_t transport) {
    if (!config) return NULL;
    config->transport = transport;
    return config;
}

uvrpc_config_t* uvrpc_config_set_max_concurrent(uvrpc_config_t* config, int max_concurrent) {
    if (!config) return NULL;
    config->max_concurrent = (max_concurrent > 0) ? max_concurrent : UVRPC_MAX_CONCURRENT_REQUESTS;
    return config;
}

/* Set the request deadline */
uvrpc_config_t* uvrpc_config_set_timeout(uvrpc_config_t* config, int timeout_ms) {
    if (!config) return NULL;
    config->timeout_ms = (timeout_ms > 0) ? timeout_ms : 0;
    return config;
}

uvrpc_config_t* uvrpc_config_set_max_pending_callbacks(uvrpc_config_t* config, int max_pending) {
    if (!config) return NULL;
    /* Validate that max_pending is a power of 2 and within limits
     * Must be >= 64 (minimum for stability) and <= UVRPC_MAX_PENDING_CALLBACKS (safety limit) */
    if (max_pending >= 64 && (max_pending & (max_pending - 1)) == 0 && 
        max_pending <= UVRPC_MAX_PENDING_CALLBACKS) {
        config->max_pending_callbacks = max_pending;
    } else {
        /* Use default value if invalid */
        config->max_pending_callbacks = UVRPC_DEFAULT_PENDING_CALLBACKS;
    }
    return config;
}

uvrpc_config_t* uvrpc_config_set_msgid_offset(uvrpc_config_t* config, uint32_t msgid_offset) {
    if (!config) return NULL;
    config->msgid_offset = msgid_offset;
    return config;
}

uvrpc_config_t* uvrpc_config_set_max_clients(uvrpc_config_t* config, int max_clients) {
    if (!config) return NULL;
    config->max_clients = max_clients;
    return config;
}

uvrpc_config_t* uvrpc_config_set_tls(uvrpc_config_t* config, const uvbus_tls_config_t* tls) {
    if (!config) return NULL;
#ifdef UVRPC_ENABLE_TLS
    if (!tls) {
        config->tls_enabled = 0;
        memset(&config->tls, 0, sizeof(config->tls));
        return config;
    }
    config->tls = *tls;
    config->tls_enabled = 1;
    return config;
#else
    (void)tls;
    return NULL;
#endif
}
