// def string/_find([]char/utf32 #text, []char/utf32 #pattern) -> (int64 #position)
#include "../rwkernel_slot.h"

static int rwkernel_string_find(const RWKernelCall *call) {
    if (call->count != 2 || !slot_string(call->inputs[0]) || !slot_string(call->inputs[1]))
        return -EINVAL;
    KVLangSlice text = call->inputs[0].body, pattern = call->inputs[1].body;
    int64_t position = -1;
    for (size_t offset = 0; offset + pattern.length <= text.length; offset += 4) {
        if (!memcmp(text.data + offset, pattern.data, pattern.length)) {
            position = offset / 4;
            break;
        }
    }
    return slot_put(call, "int64", &position, sizeof position);
}
