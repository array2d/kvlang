// def ndarray/_set(R bool|int8|int16|int32|int64|uint8|uint16|uint32|uint64|float16|bfloat16|float32|float64... #operands) -> (W [+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float16|[+]bfloat16|[+]float32|[+]float64 #array)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_set(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    uint8_t *wire;
    KVLangSlice type;
    int status = ndarray_destination(call, &wire, &type);
    bool create = status == -ENOENT;
    if (status && !create) return status;
    if (create) type = (KVLangSlice){(const uint8_t *)call->type, strlen(call->type)};
    NdarrayShape shape;
    status = ndarray_shape(type, call->inputs, call->count - 1, NULL, &shape);
    if (status) return status;
    KVLangSlot value = call->inputs[call->count - 1];
    if (!slot_is(value.type, shape.element) || value.body.length != shape.width) return -EINVAL;
    if (create) {
        wire = kvlangXvalueNewKey(call->space, call->destination.data, call->destination.length,
                                  call->anchor, KVSPACE_KEY_BINARY, NULL, shape.bytes, call->type);
        if (!wire) return -ENOMEM;
        memset(wire + KVSPACE_XVALUE_HEAD_LEN, 0, shape.bytes);
    } else if (shape.bytes != ((kvspaceXvalueHead *)wire)->bodylen) return -EINVAL;
    memcpy(wire + KVSPACE_XVALUE_HEAD_LEN + shape.width * shape.offset, value.body.data, shape.width);
    return 0;
}
