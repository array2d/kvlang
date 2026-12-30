// def xvalue/_bodylen([]bit #value) -> (int64 #bytes)
#include "../rwkernel_slot.h"

static int rwkernel_xvalue_bodylen(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    const KVLangSlot *value = call->inputs;
    int64_t length = value->body.length;
    if (value->storage == KVSPACE_STORAGE_DEVICE_MEMORY) {
        NdarrayShape shape;
        int status = ndarray_shape(value->type, NULL, 0, NULL, &shape);
        if (status) return status;
        length = shape.bytes;
    }
    return slot_put(call, "int64", &length, sizeof length);
}
