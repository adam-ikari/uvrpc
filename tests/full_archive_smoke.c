/*
 * The merged archive is the artifact users link as -l:libuvrpc_full.a: it has
 * to carry every dependency itself. Nothing else in this tree links it, so a
 * dropped archive member stayed invisible until a shell step in CI linked a
 * program through it by hand (the two-symbol check had passed while the link
 * failed). This is that link, as a build-level test.
 */

#include <stdio.h>
#include <string.h>

#include "uvrpc.h"
#include "uvrpc_allocator.h"

int main(void) {
    const char* text = uvrpc_strerror(UVRPC_ERROR_TIMEOUT);
    const char* allocator = uvrpc_allocator_get_name();

    printf("%s|%s\n", text ? text : "(null)", allocator ? allocator : "(null)");

    if (!text || strcmp(text, "Operation timed out") != 0) {
        printf("FAIL: unexpected strerror text\n");
        return 1;
    }
    if (!allocator || allocator[0] == '\0') {
        printf("FAIL: no allocator name\n");
        return 1;
    }
    return 0;
}
