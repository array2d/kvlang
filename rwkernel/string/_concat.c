// def rwkernel string/_concat([]char/utf32 #left, []char/utf32 #right) -> ([]char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_string_concat(const RWKernelCall *call) {
    if (call->count != 2 || !slot_string(call->inputs[0]) || !slot_string(call->inputs[1]))
        return -EINVAL;
    KVLangSlice left = call->inputs[0].body, right = call->inputs[1].body;
    if (left.length > UINT32_MAX || right.length > UINT32_MAX - left.length)
        return -EOVERFLOW;
    size_t length = left.length + right.length;
    uint8_t *joined = malloc(length ? length : 1);
    if (!joined)
        return -ENOMEM;
    memcpy(joined, left.data, left.length);
    memcpy(joined + left.length, right.data, right.length);
    int status = slot_put(call, "[]char/utf32", joined, length);
    free(joined);
    return status;
}
