// def compactarray/_set(int64|float64... #operands) -> ([+]int64|[+]float64 #array) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_set(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    uint8_t *wire;
    KVLangSlice type;
    int status = compact_destination(call, &wire, &type);
    if (status == -ENOENT) {
        status = compact_create(call->space, call->destination, call->anchor, call->type, NULL, 0);
        if (!status) status = compact_destination(call, &wire, &type);
    }
    if (status) return status;
    CompactShape shape;
    status = compact_shape(type, call->inputs, call->count - 1, NULL, &shape);
    if (status) return status;
    KVLangSlot value = call->inputs[call->count - 1];
    if (shape.bytes != ((kvspaceXvalueHead *)wire)->bodylen || !slot_is(value.type, shape.element) || value.body.length != shape.width)
        return -EINVAL;
    memcpy(wire + KVSPACE_XVALUE_HEAD_LEN + shape.width * shape.offset, value.body.data, shape.width);
    return 0;
}
