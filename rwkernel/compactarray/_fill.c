// def compactarray/_fill([]char/utf32 #shape) -> ([+]int64|[+]float64 #array)
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_fill(const RWKernelCall *call) {
    if (call->count != 1 || !slot_string(call->inputs[0]))
        return -EINVAL;
    KVLangSlice shape = call->inputs[0].body;
    if (shape.length != 4 * strlen(call->type))
        return -EINVAL;
    for (size_t i = 0; i < shape.length / 4; ++i) {
        uint32_t character;
        memcpy(&character, shape.data + 4 * i, 4);
        if (character != (uint8_t)call->type[i])
            return -EINVAL;
    }
    return compact_create(call->space, call->destination, call->anchor, call->type);
}
