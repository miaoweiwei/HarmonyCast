// Exercise ordinary chunked arrival of a large upload, separately from image decoding.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned reallocations;
static void *counted_realloc(void *old, size_t size) {
    ++reallocations;
    return realloc(old, size);
}
#define realloc counted_realloc
#include "../entry/src/main/cpp/uxplay-lib/http_request.c"
#undef realloc

int main(void) {
    http_request_t *request = http_request_init();
    const char *header = "PUT /photo HTTP/1.1\r\nContent-Length: 4194304\r\n\r\n";
    http_request_add_data(request, header, strlen(header));
    reallocations = 0;
    const size_t chunk_size = 4096;
    char block[4096] = {0};
    for (size_t offset = 0; offset < 4U * 1024 * 1024; offset += chunk_size) {
        block[0] = (char)(offset / chunk_size);
        assert(http_request_add_data(request, block, sizeof(block)) == HPE_OK);
    }
    int size = 0;
    const char *received = http_request_get_data(request, &size);
    assert(http_request_is_complete(request) && size == 4194304);
    assert(!http_request_has_error(request) && reallocations <= 12);
    for (int i = 0; i < size; i += chunk_size) assert(received[i] == (char)(i / chunk_size));
    printf("4 MiB HTTP upload in 1024 chunks: %u body allocations\n", reallocations);
    http_request_destroy(request);

    request = http_request_init();
    const char *over = "PUT /photo HTTP/1.1\r\nContent-Length: 8388609\r\n\r\n";
    http_request_add_data(request, over, strlen(over));
    assert(http_request_body_too_large(request));
    http_request_destroy(request);
}
