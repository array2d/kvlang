// def string/_slice(R []char/utf32 #text, R int64 #start, R int64 #end) -> (W []char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_string_slice(const RWKernelCall *call) {
    int64_t start, end;
    if (call->count != 3 || !slot_string(call->inputs[0]) ||
        !slot_integer(call->inputs[1], &start) || !slot_integer(call->inputs[2], &end))
        return -EINVAL;
    KVLangSlice text = call->inputs[0].body;
    if (start < 0 || end < start || (uint64_t)end > text.length / 4)
        return -ERANGE;
    return slot_put(call, "[]char/utf32", text.data + 4 * start, 4 * (end - start));
}
