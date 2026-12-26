// def rwkernel string/_concat([]char/utf8|[]char/utf32|[]char/ascii #left, []char/utf8|[]char/utf32|[]char/ascii #right) -> ([]char/utf8|[]char/utf32|[]char/ascii #result)
#include "../rwkernel_slot.h"

static int rwkernel_string_concat(const RWKernelCall *call) {
    if (call->count != 2)
        return -EINVAL;
    uint8_t encoding = slot_string_encoding(call->inputs[0]);
    if (!encoding || encoding != slot_string_encoding(call->inputs[1]))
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
    int status = slot_put(call, string_langtype(encoding), joined, length);
    free(joined);
    return status;
}
