/**
 * UVRPC Gateway Demo
 * 
 * Gateway ID translation example:
 * 1. Client -> gateway: msgid_raw
 * 2. Gateway -> backend: msgid_gateway
 * 3. Backend -> gateway: msgid_gateway
 * 4. Gateway -> client: msgid_raw
 */

#include "../src/uvrpc_idmap.h"
#include <stdio.h>
#include <stdlib.h>

static uvrpc_idmap_ctx_t* g_idmap = NULL;

int main() {
    printf("=== UVRPC Gateway ID Mapping Demo ===\n\n");
    
    /* Create the ID mapping context */
    g_idmap = uvrpc_idmap_ctx_new();
    
    /* Simulate 5 requests */
    printf("Simulating 5 requests:\n");
    for (int i = 1; i <= 5; i++) {
        uint32_t msgid_raw = i * 100;
        void* client_handle = (void*)(uintptr_t)i;
        
        /* ID translation */
        uint32_t msgid_gateway = uvrpc_idmap_to_gateway(g_idmap, msgid_raw, client_handle);
        
        printf("  Request #%d: msgid_raw=%u -> msgid_gateway=%u\n", i, msgid_raw, msgid_gateway);
    }
    
    printf("\nSimulating 5 responses:\n");
    for (int i = 1; i <= 5; i++) {
        uint32_t msgid_gateway = i;  /* Assume the backend returns msgid = 1,2,3,4,5 */
        
        uint32_t msgid_raw;
        void* client_handle;
        
        if (uvrpc_idmap_to_raw(g_idmap, msgid_gateway, &msgid_raw, &client_handle) == 0) {
            printf("  Response #%d: msgid_gateway=%u -> msgid_raw=%u (client=%p)\n",
                   i, msgid_gateway, msgid_raw, client_handle);
        } else {
            printf("  Response #%d: msgid_gateway=%u NOT FOUND!\n", i, msgid_gateway);
        }
    }
    
    printf("\n=== Demo Complete ===\n");
    
    uvrpc_idmap_ctx_free(g_idmap);
    return 0;
}
