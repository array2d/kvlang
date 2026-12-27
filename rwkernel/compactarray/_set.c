// def compactarray/_set(int64|float64... #operands) -> ([+]int64|[+]float64 #array)
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_set(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    uint8_t *wire;
    KVLangSlice type;
    int status = compact_destination(call, &wire, &type);
    if (status) return status;
    CompactShape shape;
    status = compact_shape(type, call->inputs, call->count - 1, NULL, &shape);
    if (status) return status;
    KVLangSlot value = call->inputs[call->count - 1];
    if (shape.bytes != ((kvspaceXvalueHead *)wire)->bodylen || !slot_is(value.type, shape.element) || value.body.length != 8)
        return -EINVAL;
    memcpy(wire + KVSPACE_XVALUE_HEAD_LEN + 8 * shape.offset, value.body.data, 8);
    return 0;
}
