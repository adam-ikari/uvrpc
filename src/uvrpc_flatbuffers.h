/**
 * UVRPC Frame Encoding/Decoding using FlatCC
 */

#ifndef UVRPC_FRAME_H
#define UVRPC_FRAME_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Frame encoding functions */
int uvrpc_encode_request(uint32_t msgid, const char* method,
                         const uint8_t* params, size_t params_size,
                         uint8_t** out_data, size_t* out_size);

int uvrpc_encode_response(uint32_t msgid, const uint8_t* result, size_t result_size,
                          uint8_t** out_data, size_t* out_size);

/* Encode a failure frame. The payload is an int32 error code followed by the
 * message bytes; the frame type is what distinguishes it from a result. */
int uvrpc_encode_error(uint32_t msgid, int32_t error_code, const char* message,
                       uint8_t** out_data, size_t* out_size);

int uvrpc_encode_response_more(uint32_t msgid, const uint8_t* result, size_t result_size,
                                uint8_t** out_data, size_t* out_size);

/* Frame decoding functions */
int uvrpc_decode_request(const uint8_t* data, size_t size,
                         uint32_t* out_msgid, char** out_method,
                         const uint8_t** out_params, size_t* out_params_size);

int uvrpc_decode_response(const uint8_t* data, size_t size,
                          uint32_t* out_msgid,
                          const uint8_t** out_result, size_t* out_result_size);

/* Get frame type */
int uvrpc_get_frame_type(const uint8_t* data, size_t size);

/* Read msgid from a frame that has first passed flatcc verification. On a
 * malformed or truncated frame this writes 0 and returns an error instead of
 * following a peer-chosen offset out of the buffer. */
int uvrpc_frame_msgid_or_zero(const uint8_t* data, size_t size, uint32_t* out_msgid);

/* Free decoded data */
void uvrpc_free_decoded(char* method);

/* Release a buffer returned by uvrpc_encode_*(). Those buffers come from
 * flatcc's own builder allocator (flatcc_builder_finalize_buffer), not from
 * uvrpc_alloc() -- handing one to uvrpc_free() is a cross-heap free under the
 * mimalloc and custom allocators. */
static inline void uvrpc_free_encoded(uint8_t* data) {
    if (data) {
        free(data);
    }
}

#ifdef __cplusplus
}
#endif

#endif /* UVRPC_FRAME_H */
