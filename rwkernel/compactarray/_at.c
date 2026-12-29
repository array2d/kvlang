// def compactarray/_at([+]int64|[+]float64 #array, int64... #indices) -> (int64|float64 #value) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_at(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    KVLangSlot array = call->inputs[0];
    CompactShape shape;
    int status = compact_shape(array.type, call->inputs + 1, call->count - 1, NULL, &shape);
    if (status)
        return status;
    if (shape.bytes != array.body.length)
        return -EBADMSG;
    return slot_put(call, shape.element, array.body.data + shape.width * shape.offset, shape.width);
}
