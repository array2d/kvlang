// def ndarray/_set(R int64|float64... #operands) -> (W [+]int64|[+]float64 #array)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_set(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    uint8_t *wire;
    KVLangSlice type;
    int status = ndarray_destination(call, &wire, &type);
    if (status == -ENOENT) {
        status = ndarray_create(call->space, call->destination, call->anchor, call->type, NULL, 0);
        if (!status) status = ndarray_destination(call, &wire, &type);
    }
    if (status) return status;
    NdarrayShape shape;
    status = ndarray_shape(type, call->inputs, call->count - 1, NULL, &shape);
    if (status) return status;
    KVLangSlot value = call->inputs[call->count - 1];
    if (shape.bytes != ((kvspaceXvalueHead *)wire)->bodylen || !slot_is(value.type, shape.element) || value.body.length != shape.width)
        return -EINVAL;
    memcpy(wire + KVSPACE_XVALUE_HEAD_LEN + shape.width * shape.offset, value.body.data, shape.width);
    return 0;
}
