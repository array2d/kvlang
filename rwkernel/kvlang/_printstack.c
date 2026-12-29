// def kvlang/_printstack([]char/utf32 #thread) -> ([]char/utf32 #result) on cpu
#include "kvlang_runtime.h"

extern int kvlangLayoutPrintstack(const char *, const char *, char *, uint32_t, char *, uint32_t);

static int rwkernel_kvlang_printstack(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    const char *input = call->inputs[0].text;
    char identifier[32];
    snprintf(identifier, sizeof identifier, "%" PRIu64, call->identifier);
    if (!*input)
        input = identifier;
    char error[4096] = "error: ";
    size_t capacity = 524288;
    char *result = malloc(capacity);
    if (!result)
        return -ENOMEM;
    int failed = kvlangLayoutPrintstack(input, call->connection, result, capacity, error + 7, sizeof error - 7);
    const char *text = failed ? error : result;
    int status = strlen(text) + 1 == capacity ? -EOVERFLOW : put_text(call, text, strlen(text));
    free(result);
    return status;
}
