// def rwkernel compactarray/_at([+]int64|[+]float64 #array, int64... #indices) -> (int64|float64 #value)
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_at(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    KVLangSlot array = call->inputs[0];
    size_t size, offset;
    const char *element;
    int status = compact_shape(array.type, call->inputs + 1, call->count - 1, &size, &offset, &element);
    if (status)
        return status;
    if (size != array.body.length)
        return -EBADMSG;
    return slot_put(call, element, array.body.data + 8 * offset, 8);
}
