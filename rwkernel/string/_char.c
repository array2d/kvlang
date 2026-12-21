// def rwkernel string/_char([]char/utf32 #value, int64 #index) -> (char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_string_char(const RWKernelCall *call) {
    int64_t index;
    if (call->count != 2 || !slot_string(call->inputs[0]) || !slot_integer(call->inputs[1], &index))
        return -EINVAL;
    KVLangSlice text = call->inputs[0].body;
    if (index < 0 || (size_t)index >= text.length / 4)
        return -ERANGE;
    return slot_put(call, "char/utf32", text.data + 4 * index, 4);
}
