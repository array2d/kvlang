// def ndarray/_numel(R [+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float16|[+]bfloat16|[+]float32|[+]float64 #array) -> (W int64 #count)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_numel(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    NdarrayShape shape;
    int status = ndarray_inspect(call->inputs[0], NULL, &shape);
    if (status) return status;
    int64_t count = shape.elements;
    return slot_put(call, "int64", &count, sizeof count);
}
