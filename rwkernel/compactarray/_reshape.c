// def compactarray/_reshape(int64... #dimensions) -> (inplace [+]int64|[+]float64 #array) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_reshape(const RWKernelCall *call) {
    if (strncmp(call->type, "[+]", 3) || !call->count || call->count > KVLANG_XVALUE_COMPACT_MAX_AXES)
        return -EINVAL;
    uint64_t dimensions[KVLANG_XVALUE_COMPACT_MAX_AXES];
    for (unsigned axis = 0; axis < call->count; ++axis) {
        int64_t width;
        if (!slot_integer(call->inputs[axis], &width) || width < 0) return -EINVAL;
        dimensions[axis] = width;
    }
    uint8_t *wire;
    KVLangSlice type;
    int status = compact_destination(call, &wire, &type);
    if (status) return status;
    return kvlangXvalueReshapeCompactArray(wire, dimensions, call->count);
}
