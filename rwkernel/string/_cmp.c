// def string/_cmp([]char/utf32 #left, []char/utf32 #right) -> (int64 #order) on cpu
#include <stdint.h>

static int64_t rwkernel_cmp(const uint8_t *left, uint64_t left_length, const uint8_t *right, uint64_t right_length) {
    for (uint64_t offset = 0; offset < left_length && offset < right_length; offset += 4) {
        uint32_t first, second;
        __builtin_memcpy(&first, left + offset, 4);
        __builtin_memcpy(&second, right + offset, 4);
        if (first != second) return first < second ? -1 : 1;
    }
    return (left_length > right_length) - (left_length < right_length);
}

#ifdef KVLANG_SLOT_KERNELS
#include "../rwkernel_slot.h"

static int rwkernel_string_cmp(const RWKernelCall *call) {
    if (call->count != 2 || !slot_string(call->inputs[0]) || !slot_string(call->inputs[1]))
        return -EINVAL;
    KVLangSlice left = call->inputs[0].body, right = call->inputs[1].body;
    int64_t order = rwkernel_cmp(left.data, left.length, right.data, right.length);
    return slot_put(call, "int64", &order, sizeof order);
}
#endif
