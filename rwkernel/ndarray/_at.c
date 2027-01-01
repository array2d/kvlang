// def ndarray/_at(R [+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float16|[+]bfloat16|[+]float32|[+]float64 #array, R int64... #indices) -> (W bool|int8|int16|int32|int64|uint8|uint16|uint32|uint64|float16|bfloat16|float32|float64 #value)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_at(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    KVLangSlot array = call->inputs[0];
    NdarrayShape shape;
    int status = ndarray_shape(array.type, call->inputs + 1, call->count - 1, NULL, &shape);
    if (status)
        return status;
    if (shape.bytes != array.body.length)
        return -EBADMSG;
    return slot_put(call, shape.element, array.body.data + shape.width * shape.offset, shape.width);
}
