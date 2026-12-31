// def ndarray/_slice(R []int64|[]float64 #array, R int64 #start, R int64 #end) -> (W []int64|[]float64 #result)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_slice(const RWKernelCall *call) {
    int64_t start, end;
    if (call->count != 3 || !slot_integer(call->inputs[1], &start) || !slot_integer(call->inputs[2], &end))
        return -EINVAL;
    KVLangSlot source = call->inputs[0];
    NdarrayShape shape;
    int status = ndarray_inspect(source, NULL, &shape);
    if (status) return status;
    if (shape.rank != 1 || start < 0 || end < start || (uint64_t)end > shape.elements) return -ERANGE;
    return ndarray_vector(call, source.body.data + start * shape.width, end - start, shape.element, shape.width);
}
