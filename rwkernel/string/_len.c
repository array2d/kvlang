// def rwkernel string/_len([]char/utf32 #value) -> (int64 #result)
#include "../rwkernel_slot.h"

static int rwkernel_string_len(const RWKernelCall *call) {
    if (call->count != 1 || !slot_string(call->inputs[0]))
        return -EINVAL;
    int64_t length = call->inputs[0].body.length / 4;
    return slot_put(call, "int64", &length, sizeof length);
}
