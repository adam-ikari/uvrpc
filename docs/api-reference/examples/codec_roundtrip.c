/* The frame codec: encode one request, inspect it, decode it back.
 * Uses the internal headers under src/ (uvrpc_msgid.h, uvrpc_flatbuffers.h),
 * which are not installed -- this page is for contributors. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "uvrpc.h"
#include "uvrpc_flatbuffers.h"
#include "uvrpc_msgid.h"

int main(void) {
    uvrpc_msgid_ctx_t* ids = uvrpc_msgid_ctx_new();
    uint32_t msgid = uvrpc_msgid_next(ids);

    uint8_t* frame = NULL;
    size_t size = 0;
    if (uvrpc_encode_request(msgid, "echo", (const uint8_t*)"hi", 3,
                             &frame, &size) != UVRPC_OK) {
        return 1;
    }
    printf("[main] msgid=%u frame=%zu bytes type=%d\n",
           msgid, size, uvrpc_get_frame_type(frame, size));
    printf("[main] first bytes: %02x %02x %02x %02x\n",
           frame[0], frame[1], frame[2], frame[3]);

    uint32_t got_id = 0;
    char* method = NULL;
    const uint8_t* params = NULL;
    size_t params_size = 0;
    int rc = uvrpc_decode_request(frame, size, &got_id, &method, &params, &params_size);
    printf("[main] decode rc=%d msgid=%u method=%s params=%.*s\n",
           rc, got_id, method ? method : "(null)",
           (int)params_size, params ? (const char*)params : "");

    uint32_t probe = 12345;
    int probe_rc = uvrpc_frame_msgid_or_zero(frame, size, &probe);
    printf("[main] msgid probe rc=%d msgid=%u\n", probe_rc, probe);

    uvrpc_free_decoded(method);
    uvrpc_free_encoded(frame);

    /* 0 is reserved: after UINT32_MAX the generator wraps to 1, not 0. */
    uvrpc_msgid_ctx_set_start(ids, UINT32_MAX);
    uint32_t last = uvrpc_msgid_next(ids);
    uint32_t after_wrap = uvrpc_msgid_next(ids);
    printf("[main] wrap: %u then %u\n", last, after_wrap);
    uvrpc_msgid_ctx_free(ids);
    return 0;
}
