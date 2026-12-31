// def kvlang/_printstack(R uint64 #thread) -> (W []char/utf32 #result)
#include "kvlang_runtime.h"
#include <kvlang/layout.h>

static int rwkernel_kvlang_printstack(HostCall *call) {
    uint64_t identifier;
    KVLangSlice input = call->inputs[0].value.body;
    if (input.length != sizeof identifier) return -EINVAL;
    memcpy(&identifier, input.data, sizeof identifier);
    char error[4096] = "error: ";
    size_t capacity = 524288;
    char *result = malloc(capacity);
    if (!result)
        return -ENOMEM;
    int failed = kvlangLayoutPrintstack(identifier, call->connection, result, capacity, error + 7, sizeof error - 7);
    const char *text = failed ? error : result;
    int status = strlen(text) + 1 == capacity ? -EOVERFLOW : put_text(call, text, strlen(text));
    free(result);
    return status;
}
