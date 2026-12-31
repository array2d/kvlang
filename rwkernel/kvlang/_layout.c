// def kvlang/_layout(R []char/utf32 #source) -> (rw /lib/, W []char/utf32 #result)
#include "kvlang_runtime.h"
#include <kvlang/layout.h>

static int rwkernel_kvlang_layout(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    const char *input = call->inputs[0].text;
    char error[4096] = "error: ";
    size_t capacity = 524288;
    char *result = malloc(capacity);
    if (!result)
        return -ENOMEM;
    KVLangSlice path = call->outputs[0].binding.path;
    int failed = kvlangLayoutIntoLibrary(call->library, path.data, path.length, input, result, capacity, error + 7, sizeof error - 7);
    const char *text = failed ? error : result;
    size_t length = strlen(text);
    int status = length + 1 == capacity ? -EOVERFLOW
        : store_text(call->space, (HostKey){.root = call->outputs[1].binding.path}, text, length);
    free(result);
    return status;
}
