// def string/_cmp([]char/utf32 #left, []char/utf32 #right) -> (int64 #order)
#include "../rwkernel_slot.h"

static int rwkernel_string_cmp(const RWKernelCall *call) {
    if (call->count != 2 || !slot_string(call->inputs[0]) || !slot_string(call->inputs[1]))
        return -EINVAL;
    KVLangSlice left = call->inputs[0].body, right = call->inputs[1].body;
    int64_t order = (left.length > right.length) - (left.length < right.length);
    for (size_t offset = 0; offset < left.length && offset < right.length; offset += 4) {
        uint32_t first, second;
        memcpy(&first, left.data + offset, 4);
        memcpy(&second, right.data + offset, 4);
        if (first != second) {
            order = first < second ? -1 : 1;
            break;
        }
    }
    return slot_put(call, "int64", &order, sizeof order);
}
