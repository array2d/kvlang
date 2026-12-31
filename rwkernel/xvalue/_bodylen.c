// def xvalue/_bodylen(R []bit #value) -> (W int64 #bytes)
#include "../rwkernel_slot.h"

static int xvalue_body_length(const KVLangSlot *value, uint64_t *length) {
    if (value->storage == KVSPACE_STORAGE_INLINE) {
        *length = value->body.length;
        return 0;
    }
    NdarrayShape shape;
    int status = ndarray_shape(value->type, NULL, 0, NULL, &shape);
    if (status) return status;
    *length = shape.bytes;
    return 0;
}

static int rwkernel_xvalue_bodylen(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    uint64_t length;
    int status = xvalue_body_length(call->inputs, &length);
    if (status) return status;
    return slot_put(call, "int64", &length, sizeof length);
}
