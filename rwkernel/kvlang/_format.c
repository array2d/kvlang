// def kvlang/_format([]char/utf32 #source) -> ([]char/utf32 #result) on cpu
#include "kvlang_runtime.h"

extern int kvlangLayoutFormat(const char *, char *, uint32_t, char *, uint32_t);

static int rwkernel_kvlang_format(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    const char *input = call->inputs[0].text;
    char error[4096] = "error: ";
    size_t capacity = 4 * call->inputs[0].length + 65536;
    char *result = malloc(capacity);
    if (!result)
        return -ENOMEM;
    int failed = kvlangLayoutFormat(input, result, capacity, error + 7, sizeof error - 7);
    const char *text = failed ? error : result;
    int status = strlen(text) + 1 == capacity ? -EOVERFLOW : put_text(call, text, strlen(text));
    free(result);
    return status;
}
